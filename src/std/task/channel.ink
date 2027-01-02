// std.task.channel — Cancellation-safe AsyncChannel (MPMC bounded/unbounded) and single-use AsyncOneshot.

from std.atomic import Atomic, MemoryOrder;
from std.collections import Deque, List;
from std.concurrency import RawMutex;
from std.core import trapContractAssertion;
from std.memory import Arc;
from std.task import CompletionSource, Task, fromCallback;
from .sync import DeferAction, WaitQueue;

// ============================================================================
// AsyncChannel[T] — Cancellation-safe async MPMC channel (fast single-lock wakeup)
// ============================================================================

template[T: type] where (isMovable(T))
#[noncopyable, nonmovable]
private struct AsyncChanState {
    public var mtx: RawMutex;
    #[mutable]
    public var queue: Deque[T];
    public var capacity: usize;
    #[mutable]
    public var closed: bool;
    #[mutable]
    public var senderCount: usize;
    #[mutable]
    public var receiverCount: usize;
    public var hasRecvWaiters: Atomic[u8];
    public var hasSendWaiters: Atomic[u8];
    #[mutable]
    public var recvWaiters: WaitQueue[DeferAction];
    #[mutable]
    public var sendWaiters: WaitQueue[DeferAction];

    public func __construct__(&self, capacity: usize) -> void {
        self.mtx = RawMutex();
        self.queue = Deque[T]();
        self.capacity = capacity;
        self.closed = false;
        self.senderCount = 1;
        self.receiverCount = 1;
        self.hasRecvWaiters = Atomic[u8](0);
        self.hasSendWaiters = Atomic[u8](0);
        self.recvWaiters = WaitQueue[DeferAction]();
        self.sendWaiters = WaitQueue[DeferAction]();
    }
}

template[T: type] where (isMovable(T))
private func wakeOneChanWaiter(state: &const Arc[AsyncChanState[T]], isRecv: bool) -> void {
    const s: &const AsyncChanState[T] = state.get();
    if (isRecv) {
        if (s.hasRecvWaiters.load(MemoryOrder.Acquire) == 0) {
            return;
        }
    } else {
        if (s.hasSendWaiters.load(MemoryOrder.Acquire) == 0) {
            return;
        }
    }
    while (true) {
        var waiter = optional[CompletionSource[DeferAction]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (isRecv) {
                if (s.queue.isEmpty() && !s.closed) {
                    return;
                }
                waiter = s.recvWaiters.popFront();
                if (s.recvWaiters.isEmpty()) {
                    s.hasRecvWaiters.store(0, MemoryOrder.Release);
                }
            } else {
                if (!s.closed && s.capacity > 0 && s.queue.len() >= s.capacity) {
                    return;
                }
                waiter = s.sendWaiters.popFront();
                if (s.sendWaiters.isEmpty()) {
                    s.hasSendWaiters.store(0, MemoryOrder.Release);
                }
            }
        }
        if (!waiter.hasValue()) {
            return;
        }
        const relayState = state.clone();
        var tok = DeferAction(lambda[relayState = move(relayState), isRecv]() -> void {
            wakeOneChanWaiter[T](relayState, isRecv);
        });
        var unused = waiter.value().tryComplete(move(tok));
        if (!unused.hasValue()) {
            return;
        }
        var ret = unused.take();
        ret.disarm();
    }
}

private func wakeAllChanWaiters(toWake: &List[CompletionSource[DeferAction]]) -> void {
    for (var i: usize = 0; i < toWake.len(); i += 1) {
        var unused = toWake[i].tryComplete(DeferAction.noop());
        if (unused.hasValue()) {
            var ret = unused.take();
            ret.disarm();
        }
    }
}

template[T: type] where (isMovable(T))
private func waitSendSlot(st: Arc[AsyncChanState[T]]) -> Task[DeferAction] {
    return fromCallback[DeferAction](lambda[st = move(st)](src: CompletionSource[DeferAction]) -> func() -> void {
        const sh: &const AsyncChanState[T] = st.get();
        var id: u64 = 0;
        var ready = false;
        {
            var g = sh.mtx.lock();
            _ = &g;
            if (sh.closed || sh.capacity == 0 || sh.queue.len() < sh.capacity) {
                ready = true;
            } else {
                id = sh.sendWaiters.push(src);
                sh.hasSendWaiters.store(1, MemoryOrder.Release);
            }
        }
        if (ready) {
            var unused = src.tryComplete(DeferAction.noop());
            if (unused.hasValue()) {
                var ret = unused.take();
                ret.disarm();
            }
            return lambda[src = move(src)]() -> void {
                src.confirmStopped();
            };
        }
        return lambda[st = st.clone(), src = move(src), id]() -> void {
            const s: &const AsyncChanState[T] = st.get();
            {
                var g = s.mtx.lock();
                _ = &g;
                _ = s.sendWaiters.removeById(id);
                if (s.sendWaiters.isEmpty()) {
                    s.hasSendWaiters.store(0, MemoryOrder.Release);
                }
            }
            src.confirmStopped();
        };
    });
}

template[T: type] where (isMovable(T))
private func waitRecvSlot(st: Arc[AsyncChanState[T]]) -> Task[DeferAction] {
    return fromCallback[DeferAction](lambda[st = move(st)](src: CompletionSource[DeferAction]) -> func() -> void {
        const sh: &const AsyncChanState[T] = st.get();
        var id: u64 = 0;
        var ready = false;
        {
            var g = sh.mtx.lock();
            _ = &g;
            if (!sh.queue.isEmpty() || sh.closed) {
                ready = true;
            } else {
                id = sh.recvWaiters.push(src);
                sh.hasRecvWaiters.store(1, MemoryOrder.Release);
            }
        }
        if (ready) {
            var unused = src.tryComplete(DeferAction.noop());
            if (unused.hasValue()) {
                var ret = unused.take();
                ret.disarm();
            }
            return lambda[src = move(src)]() -> void {
                src.confirmStopped();
            };
        }
        return lambda[st = st.clone(), src = move(src), id]() -> void {
            const s: &const AsyncChanState[T] = st.get();
            {
                var g = s.mtx.lock();
                _ = &g;
                _ = s.recvWaiters.removeById(id);
                if (s.recvWaiters.isEmpty()) {
                    s.hasRecvWaiters.store(0, MemoryOrder.Release);
                }
            }
            src.confirmStopped();
        };
    });
}

template[T: type] where (isMovable(T))
private async func sendToState(st: Arc[AsyncChanState[T]], value: T) -> Task[bool] {
    var pending = optional[T](move(value));
    while (true) {
        const s: &const AsyncChanState[T] = st.get();
        var needWait = false;
        var hasWaiter = false;
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.closed) {
                return false;
            }
            if (s.capacity == 0 || s.queue.len() < s.capacity) {
                s.queue.pushBack(pending.take());
                hasWaiter = !s.recvWaiters.isEmpty();
            } else {
                needWait = true;
            }
        }
        if (!needWait) {
            if (hasWaiter) {
                wakeOneChanWaiter[T](st, true);
            }
            return true;
        }
        var tok = await waitSendSlot[T](st.clone());
        tok.disarm();
    }
}

template[T: type] where (isMovable(T))
private async func recvFromState(st: Arc[AsyncChanState[T]]) -> Task[optional[T]] {
    while (true) {
        const s: &const AsyncChanState[T] = st.get();
        var item = optional[T]();
        var isClosed = false;
        var hasWaiter = false;
        {
            var g = s.mtx.lock();
            _ = &g;
            item = s.queue.popFront();
            if (item.hasValue()) {
                hasWaiter = !s.sendWaiters.isEmpty();
            } elif (s.closed) {
                isClosed = true;
            }
        }
        if (item.hasValue()) {
            if (hasWaiter) {
                wakeOneChanWaiter[T](st, false);
            }
            return item;
        }
        if (isClosed) {
            return optional[T]();
        }
        var tok = await waitRecvSlot[T](st.clone());
        tok.disarm();
    }
}

private async func immediateFalseTask() -> Task[bool] {
    return false;
}

template[T: type] where (isMovable(T))
private async func immediateNoneTask() -> Task[optional[T]] {
    return optional[T]();
}

template[T: type] where (isMovable(T))
public struct AsyncSender {
    private var state: optional[Arc[AsyncChanState[T]]];

    private func __construct__(&self) -> void {
        self.state = optional[Arc[AsyncChanState[T]]]();
    }

    private func __construct__(&self, state: Arc[AsyncChanState[T]]) -> void {
        self.state = optional[Arc[AsyncChanState[T]]](move(state));
    }

    private func releaseSender(&self) -> void {
        if (!self.state.hasValue()) {
            return;
        }
        var owned = self.state.take();
        if (owned.strongCount() > 0) {
            const s: &const AsyncChanState[T] = owned.get();
            var recvToWake = List[CompletionSource[DeferAction]]();
            var sendToWake = List[CompletionSource[DeferAction]]();
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.senderCount > 0) {
                    s.senderCount -= 1;
                    if (s.senderCount == 0) {
                        s.closed = true;
                        recvToWake = s.recvWaiters.drainAll();
                        sendToWake = s.sendWaiters.drainAll();
                    }
                }
            }
            wakeAllChanWaiters(recvToWake);
            wakeAllChanWaiters(sendToWake);
        }
    }

    public func trySend(&const self, value: T) -> bool {
        if (!self.state.hasValue()) {
            return false;
        }
        const s: &const AsyncChanState[T] = self.state.value().get();
        var hasWaiter = false;
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.closed || (s.capacity > 0 && s.queue.len() >= s.capacity)) {
                return false;
            }
            s.queue.pushBack(move(value));
            hasWaiter = !s.recvWaiters.isEmpty();
        }
        if (hasWaiter) {
            wakeOneChanWaiter[T](self.state.value(), true);
        }
        return true;
    }

    public func send(&const self, value: T) -> Task[bool] {
        if (!self.state.hasValue()) {
            return immediateFalseTask();
        }
        return sendToState[T](self.state.value().clone(), move(value));
    }

    public func close(&const self) -> void {
        if (!self.state.hasValue()) {
            return;
        }
        const s: &const AsyncChanState[T] = self.state.value().get();
        var recvToWake = List[CompletionSource[DeferAction]]();
        var sendToWake = List[CompletionSource[DeferAction]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.closed = true;
            recvToWake = s.recvWaiters.drainAll();
            sendToWake = s.sendWaiters.drainAll();
        }
        wakeAllChanWaiters(recvToWake);
        wakeAllChanWaiters(sendToWake);
    }

    public func clone(&const self) -> Self {
        if (!self.state.hasValue()) {
            return Self();
        }
        const s: &const AsyncChanState[T] = self.state.value().get();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.senderCount += 1;
        }
        return Self(self.state.value().clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseSender();
        if (other.state.hasValue()) {
            const s: &const AsyncChanState[T] = other.state.value().get();
            {
                var g = s.mtx.lock();
                _ = &g;
                s.senderCount += 1;
            }
            self.state = optional[Arc[AsyncChanState[T]]](other.state.value().clone());
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseSender();
        swap(self.state, other.state);
    }

    public func __deinit__(&self) -> void {
        self.releaseSender();
    }
}

template[T: type] where (isMovable(T))
public struct AsyncReceiver {
    private var state: optional[Arc[AsyncChanState[T]]];

    private func __construct__(&self) -> void {
        self.state = optional[Arc[AsyncChanState[T]]]();
    }

    private func __construct__(&self, state: Arc[AsyncChanState[T]]) -> void {
        self.state = optional[Arc[AsyncChanState[T]]](move(state));
    }

    private func releaseReceiver(&self) -> void {
        if (!self.state.hasValue()) {
            return;
        }
        var owned = self.state.take();
        if (owned.strongCount() > 0) {
            const s: &const AsyncChanState[T] = owned.get();
            var sendToWake = List[CompletionSource[DeferAction]]();
            var recvToWake = List[CompletionSource[DeferAction]]();
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.receiverCount > 0) {
                    s.receiverCount -= 1;
                    if (s.receiverCount == 0) {
                        s.closed = true;
                        s.queue.clear();
                        sendToWake = s.sendWaiters.drainAll();
                        recvToWake = s.recvWaiters.drainAll();
                    }
                }
            }
            wakeAllChanWaiters(sendToWake);
            wakeAllChanWaiters(recvToWake);
        }
    }

    public func tryRecv(&const self) -> optional[T] {
        if (!self.state.hasValue()) {
            return optional[T]();
        }
        const s: &const AsyncChanState[T] = self.state.value().get();
        var item = optional[T]();
        var hasWaiter = false;
        {
            var g = s.mtx.lock();
            _ = &g;
            item = s.queue.popFront();
            if (item.hasValue()) {
                hasWaiter = !s.sendWaiters.isEmpty();
            }
        }
        if (hasWaiter) {
            wakeOneChanWaiter[T](self.state.value(), false);
        }
        return item;
    }

    public func recv(&const self) -> Task[optional[T]] {
        if (!self.state.hasValue()) {
            return immediateNoneTask[T]();
        }
        return recvFromState[T](self.state.value().clone());
    }

    public func clone(&const self) -> Self {
        if (!self.state.hasValue()) {
            return Self();
        }
        const s: &const AsyncChanState[T] = self.state.value().get();
        {
            var g = s.mtx.lock();
            _ = &g;
            s.receiverCount += 1;
        }
        return Self(self.state.value().clone());
    }

    public func __copy__(&const self) -> Self {
        return self.clone();
    }

    public func __assign__(&self, other: &const Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseReceiver();
        if (other.state.hasValue()) {
            const s: &const AsyncChanState[T] = other.state.value().get();
            {
                var g = s.mtx.lock();
                _ = &g;
                s.receiverCount += 1;
            }
            self.state = optional[Arc[AsyncChanState[T]]](other.state.value().clone());
        }
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.releaseReceiver();
        swap(self.state, other.state);
    }

    public func __deinit__(&self) -> void {
        self.releaseReceiver();
    }
}

template[T: type] where (isMovable(T))
public func asyncChannel(capacity: usize = 0) -> tuple[AsyncSender[T], AsyncReceiver[T]] {
    var st = Arc[AsyncChanState[T]].make(capacity);
    var rx = AsyncReceiver[T](st.clone());
    var tx = AsyncSender[T](move(st));
    return (move(tx), move(rx));
}

template[T: type] where (isMovable(T))
public func unboundedAsyncChannel() -> tuple[AsyncSender[T], AsyncReceiver[T]] {
    return asyncChannel[T](0);
}

template[T: type] where (isMovable(T))
public func boundedAsyncChannel(capacity: usize) -> tuple[AsyncSender[T], AsyncReceiver[T]] {
    if (capacity == 0) {
        trapContractAssertion();
    }
    return asyncChannel[T](capacity);
}

// ============================================================================
// AsyncOneshot[T] — True single-use non-copyable async oneshot channel
// ============================================================================

template[T: type] where (isMovable(T))
#[noncopyable, nonmovable]
private struct AsyncOneshotState {
    public var mtx: RawMutex;
    #[mutable]
    public var value: optional[T];
    #[mutable]
    public var closed: bool;
    #[mutable]
    public var waiter: optional[CompletionSource[optional[T]]];

    public func __construct__(&self) -> void {
        self.mtx = RawMutex();
        self.value = optional[T]();
        self.closed = false;
        self.waiter = optional[CompletionSource[optional[T]]]();
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct AsyncOneshotSender {
    private var state: Arc[AsyncOneshotState[T]];
    private var active: bool;

    private func __construct__(&self, state: Arc[AsyncOneshotState[T]]) -> void {
        self.state = move(state);
        self.active = true;
    }

    private func closeWithoutSending(&self) -> void {
        if (!self.active) {
            return;
        }
        self.active = false;
        if (self.state.strongCount() > 0) {
            const s: &const AsyncOneshotState[T] = self.state.get();
            var w = optional[CompletionSource[optional[T]]]();
            {
                var g = s.mtx.lock();
                _ = &g;
                s.closed = true;
                if (s.waiter.hasValue()) {
                    w = optional[CompletionSource[optional[T]]](s.waiter.take());
                }
            }
            if (w.hasValue()) {
                _ = w.value().complete(optional[T]());
            }
        }
    }

    public func send(self, value: T) -> bool {
        var owned = move(self);
        if (!owned.active) {
            return false;
        }
        owned.active = false;
        const s: &const AsyncOneshotState[T] = owned.state.get();
        var w = optional[CompletionSource[optional[T]]]();
        {
            var g = s.mtx.lock();
            _ = &g;
            if (s.closed) {
                return false;
            }
            s.closed = true;
            if (s.waiter.hasValue()) {
                w = optional[CompletionSource[optional[T]]](s.waiter.take());
            } else {
                s.value = optional[T](move(value));
                return true;
            }
        }
        if (w.hasValue()) {
            return w.value().complete(optional[T](move(value)));
        }
        return false;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.closeWithoutSending();
        swap(self.state, other.state);
        self.active = other.active;
        other.active = false;
    }

    public func __deinit__(&self) -> void {
        self.closeWithoutSending();
    }
}

template[T: type] where (isMovable(T))
#[noncopyable]
public struct AsyncOneshotReceiver {
    private var state: Arc[AsyncOneshotState[T]];
    #[mutable]
    private var active: bool;

    private func __construct__(&self, state: Arc[AsyncOneshotState[T]]) -> void {
        self.state = move(state);
        self.active = true;
    }

    private func closeReceiver(&self) -> void {
        if (!self.active) {
            return;
        }
        self.active = false;
        if (self.state.strongCount() > 0) {
            const s: &const AsyncOneshotState[T] = self.state.get();
            var g = s.mtx.lock();
            _ = &g;
            s.closed = true;
            s.waiter = optional[CompletionSource[optional[T]]]();
        }
    }

    public func tryRecv(&self) -> optional[T] {
        if (!self.active) {
            return optional[T]();
        }
        const s: &const AsyncOneshotState[T] = self.state.get();
        var g = s.mtx.lock();
        _ = &g;
        if (s.value.hasValue()) {
            self.active = false;
            return optional[T](s.value.take());
        }
        return optional[T]();
    }

    public func recv(self) -> Task[optional[T]] {
        var owned = move(self);
        if (!owned.active) {
            return fromCallback[optional[T]](lambda(src: CompletionSource[optional[T]]) -> func() -> void {
                _ = src.complete(optional[T]());
                return lambda[src = move(src)]() -> void {
                    src.confirmStopped();
                };
            });
        }
        // Keep owned receiver alive inside the start closure so dropping the Task unpolled still closes the channel.
        return fromCallback[optional[T]](lambda[owned = move(owned)](src: CompletionSource[optional[T]]) -> func() -> void {
            owned.active = false;
            const st = owned.state.clone();
            const s: &const AsyncOneshotState[T] = st.get();
            var immediate = false;
            var immVal = optional[T]();
            {
                var g = s.mtx.lock();
                _ = &g;
                if (s.value.hasValue()) {
                    immVal = optional[T](s.value.take());
                    immediate = true;
                } elif (s.closed) {
                    immediate = true;
                } else {
                    s.waiter = optional[CompletionSource[optional[T]]](src);
                }
            }
            if (immediate) {
                _ = src.complete(move(immVal));
                return lambda[src = move(src)]() -> void {
                    src.confirmStopped();
                };
            }
            return lambda[st = move(st), src = move(src)]() -> void {
                const sh: &const AsyncOneshotState[T] = st.get();
                {
                    var g = sh.mtx.lock();
                    _ = &g;
                    sh.closed = true;
                    sh.waiter = optional[CompletionSource[optional[T]]]();
                }
                src.confirmStopped();
            };
        });
    }

    public func __move_assign__(&self, other: &Self) -> void {
        if (addrOf(self) == addrOf(other)) {
            return;
        }
        self.closeReceiver();
        swap(self.state, other.state);
        self.active = other.active;
        other.active = false;
    }

    public func __deinit__(&self) -> void {
        self.closeReceiver();
    }
}

template[T: type] where (isMovable(T))
public func asyncOneshot() -> tuple[AsyncOneshotSender[T], AsyncOneshotReceiver[T]] {
    var st = Arc[AsyncOneshotState[T]].make();
    var rx = AsyncOneshotReceiver[T](st.clone());
    var tx = AsyncOneshotSender[T](move(st));
    return (move(tx), move(rx));
}
