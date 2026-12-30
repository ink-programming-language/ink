// std.iter — Synchronous and asynchronous generator handles and iteration adapters (docs/std/generator.md).

from std.task import Task;

#[abi("C"), linkImport("__ink_generator_sync_next")]
private func rtGeneratorSyncNext(frame: *u8, dispatch: *const u8, out: *u8) -> u8;

#[abi("C"), linkImport("__ink_generator_destroy")]
private func rtGeneratorDestroy(frame: *u8, dispatch: *const u8) -> void;

private comptime const GenYielded: u8 = 1;

template[T: type]
private union GeneratorSlot {
    var empty: u8 = 0;
    var item: T;
}

template[T: type]
#[noncopyable]
public struct Generator {
    private var frame: *u8;
    private var dispatch: *const u8;

    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void {
        self.frame = frame;
        self.dispatch = dispatch;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        swap(self.frame, other.frame);
        swap(self.dispatch, other.dispatch);
    }

    public func next(&self) -> optional[T] {
        if (self.frame == nullptr || self.dispatch == nullptr) {
            return optional[T]();
        }
        var slot = GeneratorSlot[T]();
        const status = rtGeneratorSyncNext(self.frame, self.dispatch, ptrCast[*u8](addrOf(slot.item)));
        if (status == GenYielded) {
            return optional[T](move(slot).item);
        }
        return optional[T]();
    }

    public func items(&self) -> GeneratorItems[T] {
        return GeneratorItems[T](self);
    }

    public func __deinit__(&self) -> void {
        if (self.frame != nullptr && self.dispatch != nullptr) {
            rtGeneratorDestroy(self.frame, self.dispatch);
            self.frame = nullptr;
            self.dispatch = nullptr;
        }
    }
}

template[T: type]
public func consume(source: Generator[T]) -> OwnedItems[T] {
    return OwnedItems[T](move(source));
}

template[T: type]
#[noncopyable]
public struct OwnedItems {
    #[mutable]
    private var source: Generator[T];

    public func __iter__(&const self) -> GeneratorIterator[T] {
        return GeneratorIterator[T](self.source);
    }
}

template[T: type]
public struct GeneratorItems {
    private const source: &Generator[T];

    public func __iter__(&const self) -> GeneratorIterator[T] {
        return GeneratorIterator[T](self.source);
    }
}

template[T: type]
public struct GeneratorIterator {
    private const source: &Generator[T];

    public func __next__(&self) -> optional[T] {
        return self.source.next();
    }
}

template[T: type]
#[noncopyable]
public struct AsyncGenerator {
    private var frame: *u8;
    private var dispatch: *const u8;

    private func __construct__(&self, frame: *u8, dispatch: *const u8) -> void {
        self.frame = frame;
        self.dispatch = dispatch;
    }

    public func __move_assign__(&self, other: &Self) -> void {
        swap(self.frame, other.frame);
        swap(self.dispatch, other.dispatch);
    }

    public func next(&self) -> Task[optional[T]] {}

    public func __deinit__(&self) -> void {
        if (self.frame != nullptr && self.dispatch != nullptr) {
            rtGeneratorDestroy(self.frame, self.dispatch);
            self.frame = nullptr;
            self.dispatch = nullptr;
        }
    }
}
