template[T: type]
union OptionalStorage {
    var empty: u8 = 0;
    var item: T;
}

// Prevent synthesized copies when a conditional protocol below is absent.
#[noncopyable]
struct OptionalState {
    var engaged: bool;
}

template[T: type]
public struct optional {
    var storage: OptionalStorage[T];
    var state: OptionalState;

    public func __construct__(&self) -> void {
        self.storage = OptionalStorage[T]();
        self.state = OptionalState(false);
    }

    comptime if (isMovable(T)) ${
        public func __construct__(&self, item: T) -> void {
            self.storage = OptionalStorage[T](item = move(item));
            self.state = OptionalState(true);
        }

        public func take(&self) -> T {
            _ = checkCast[*T](self.asMutPtr());
            // Move the owned union so even a non-final class is taken as a complete field.
            const slot = std.builtin.addrOf(self.storage);
            const result = ptrTake(slot).item;
            _ = new[slot] OptionalStorage[T]();
            self.state.engaged = false;
            return move(result);
        }
    } else ${
        comptime if (isCopyConstructible(T)) ${
            public func __construct__(&self, item: &const T) -> void {
                self.storage = OptionalStorage[T](item = item);
                self.state = OptionalState(true);
            }
        }
    }

    public func hasValue(&const self) -> bool {
        return self.state.engaged;
    }

    public func asPtr(&const self) -> *const T {
        if (self.state.engaged) {
            return std.builtin.addrOf(self.storage.item);
        }
        return nullptr;
    }

    public func asMutPtr(&self) -> *T {
        if (self.state.engaged) {
            return std.builtin.addrOf(self.storage.item);
        }
        return nullptr;
    }

    public func value(&const self) -> &const T {
        return *checkCast[*const T](self.asPtr());
    }

    public func reset(&self) -> void {
        if (self.state.engaged) {
            self.storage.item.__deinit__();
            self.storage.empty = 0;
            self.state.engaged = false;
        }
    }

    template[Args: type...]
    public func emplace(&self, forward args: Args...) -> &T {
        self.reset();
        _ = new[std.builtin.addrOf(self.storage.item)] T(forward(args)...);
        self.state.engaged = true;
        return self.storage.item;
    }

    comptime if (isCopyConstructible(T)) ${
        public func __copy__(&const self) -> Self {
            if (self.state.engaged) {
                return Self(self.storage.item);
            }
            return Self();
        }
    }

    comptime if (isCopyConstructible(T) && isCopyAssignable(T)) ${
        public func __assign__(&self, other: &const Self) -> void {
            if (!other.hasValue()) {
                self.reset();
            } else {
                if (self.state.engaged) {
                    *std.builtin.addrOf(self.storage.item) = other.storage.item;
                } else {
                    self.storage.item = other.storage.item;
                    self.state.engaged = true;
                }
            }
        }
    }

    func __deinit__(&self) -> void {
        self.reset();
    }
}
