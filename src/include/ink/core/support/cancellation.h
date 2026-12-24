#ifndef INK_CORE_SUPPORT_CANCELLATION_H
#define INK_CORE_SUPPORT_CANCELLATION_H

#include <atomic>
#include <memory>
#include <utility>

namespace ink::core
{
    class CancellationSource;

    class CancellationToken final
    {
        public:
            CancellationToken() noexcept = default;

            bool valid() const noexcept
            {
                return Flag != nullptr;
            }

            bool isCancelled() const noexcept
            {
                return Flag != nullptr && Flag->load(std::memory_order_relaxed);
            }

        private:
            explicit CancellationToken(std::shared_ptr<const std::atomic<bool>> Flag) noexcept
                : Flag(std::move(Flag))
            {
            }

            std::shared_ptr<const std::atomic<bool>> Flag;

            friend class CancellationSource;
    };

    class CancellationSource final
    {
        public:
            CancellationSource()
                : Flag(std::make_shared<std::atomic<bool>>(false))
            {
            }

            CancellationToken token() const noexcept
            {
                return CancellationToken(Flag);
            }

            void cancel() noexcept
            {
                if (Flag != nullptr)
                {
                    Flag->store(true, std::memory_order_relaxed);
                }
            }

            bool isCancelled() const noexcept
            {
                return Flag != nullptr && Flag->load(std::memory_order_relaxed);
            }

        private:
            std::shared_ptr<std::atomic<bool>> Flag;
    };
} // namespace ink::core

#endif
