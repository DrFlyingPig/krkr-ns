#pragma once
// Isolated experiment only. No production ABI or thread-safety guarantee.
#include <functional>
#include <exception>
#include <memory>
#include "tjsInterface.h"
#include "transaction_test_hooks.h"
namespace TJS {
iTJSDispatch2 *UnsafeArrayFactoryNoCreateImpl();
iTJSDispatch2 *UnsafeDictionaryFactoryNoCreateImpl();
}
namespace krkr_exact_proof {
using TJS::iTJSDispatch2;
using Callback = std::function<void()>;
using SavePointLookup = std::function<bool(tjs_int64 point, tjs_int &line)>;
using SavePointSlotRead = std::function<bool(tjs_int index, TJS::tTJSVariant &value)>;
// A no-allocation linked stack. Only the exact class factory being scanned is
// exempt; pending objects visited by nested callbacks still materialize.
struct FactoryScanScope {
    iTJSDispatch2 *target;
    FactoryScanScope *previous;
    explicit FactoryScanScope(iTJSDispatch2 *) noexcept;
    ~FactoryScanScope();
    FactoryScanScope(const FactoryScanScope &) = delete;
    FactoryScanScope &operator=(const FactoryScanScope &) = delete;
};
// Hold exact pending receivers across the complete outer dispatch, including
// a distinct pending objthis. No foreign plugin object is retained here.
struct DispatchHold {
    iTJSDispatch2 *receiver=nullptr, *context=nullptr;
    DispatchHold(iTJSDispatch2 *, iTJSDispatch2 *);
    ~DispatchHold() noexcept(false);
    DispatchHold(const DispatchHold &)=delete;
    DispatchHold &operator=(const DispatchHold &)=delete;
    // Release at the NativeInstanceSupport return boundary. False means the
    // receiver was destroyed and its borrowed native pointer cannot be used.
    bool ReleaseReceiver();
};
void BeforeStoredEnum(iTJSDispatch2 *object);

void CaptureFactory(iTJSDispatch2 *factory, bool array) noexcept;
void ForgetFactory(iTJSDispatch2 *factory) noexcept;
bool FactoriesPristine() noexcept;
bool Register(iTJSDispatch2 *object, Callback callback, SavePointLookup savePoint = {},
    SavePointSlotRead slot = {});
bool SavePointIndexEnabled() noexcept;
bool FindPendingSavePointLine(iTJSDispatch2 *object, tjs_int64 point, tjs_int &line) noexcept;
bool SavePointSlotEnabled() noexcept;
bool SavePointMultiSlotEnabled() noexcept;
bool SavePointKeepRehashEnabled() noexcept;
inline constexpr std::size_t SavePointSlotLimit = 8;
enum class SavePointAccess { Restore, Play };

// The interpreter may arm this only for the exact save-position getLine call.
// Pin both the registry generation and native Array for that call's lifetime.
class SavePointSlotScope {
    std::shared_ptr<void> entry;
    SavePointSlotScope *previous = nullptr;
    iTJSDispatch2 *rows = nullptr;
    tjs_int line;
    SavePointAccess origin;
    bool consumed = false;
    friend class SavePointNamedLookupScope;
    friend class SavePointNamedRehashScope;
    friend bool TryReadScopedSavePointSlot(iTJSDispatch2 *, iTJSDispatch2 *,
        tjs_uint32, tjs_int, TJS::tTJSVariant &);
public:
    SavePointSlotScope(iTJSDispatch2 *rows, tjs_int line,
        SavePointAccess origin = SavePointAccess::Restore) noexcept;
    ~SavePointSlotScope() noexcept;
    SavePointSlotScope(const SavePointSlotScope &) = delete;
    SavePointSlotScope &operator=(const SavePointSlotScope &) = delete;
};
// The VM arms the default lookup only inside exact getLine PC21. The
// getter may use the rehash lease only on this Play's proven slot receiver.
class SavePointNamedLookupScope {
    SavePointNamedLookupScope *previous = nullptr;
    SavePointSlotScope *slot = nullptr;
    bool taken = false;
    friend class SavePointNamedRehashScope;
public:
    SavePointNamedLookupScope() noexcept;
    ~SavePointNamedLookupScope() noexcept;
    SavePointNamedLookupScope(const SavePointNamedLookupScope &) = delete;
    SavePointNamedLookupScope &operator=(const SavePointNamedLookupScope &) = delete;
};

class SavePointNamedRehashScope {
    std::shared_ptr<void> entry;
    tjs_int line = -1;
public:
    SavePointNamedRehashScope(iTJSDispatch2 *object, iTJSDispatch2 *objthis) noexcept;
    ~SavePointNamedRehashScope() noexcept;
    explicit operator bool() const noexcept { return static_cast<bool>(entry); }
    tjs_int Line() const noexcept { return line; }
    SavePointNamedRehashScope(const SavePointNamedRehashScope &) = delete;
    SavePointNamedRehashScope &operator=(const SavePointNamedRehashScope &) = delete;
};

bool TryReadScopedSavePointSlot(iTJSDispatch2 *object, iTJSDispatch2 *objthis,
    tjs_uint32 flags, tjs_int index, TJS::tTJSVariant &result);
std::size_t CopyEscapedSavePointSlots(iTJSDispatch2 *object,
    tjs_int (&lines)[SavePointSlotLimit], TJS::tTJSVariant *values);
tjs_int SavePointParentProbeLine(iTJSDispatch2 *object) noexcept;
void MarkSavePointRowForProbe(const TJS::tTJSVariant &value, tjs_int line) noexcept;
void Access(iTJSDispatch2 *object);
void Forget(iTJSDispatch2 *object) noexcept;
void Poison(iTJSDispatch2 *object, std::exception_ptr failure) noexcept;
void ObserveDestruction(iTJSDispatch2 *object) noexcept;
// These callbacks exist only in this isolated contract build.
struct TransactionScope {
    iTJSDispatch2 *target, *stage;
    TransactionScope *previous;
    TransactionScope(iTJSDispatch2 *, iTJSDispatch2 *) noexcept;
    ~TransactionScope();
};
void TransactionPoint(krkr_lazy_transaction_test::Point, iTJSDispatch2 *, std::size_t);

bool BeforeClassMutation(iTJSDispatch2 *object);
}
