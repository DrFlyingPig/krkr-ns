#include "tjs_model_callback.h"

#if defined(KRKRNS_EMOTE_ENGINE_HOST)

#include "tjsObject.h"

#include <limits>
#include <memory>

namespace emoteplayer {
namespace host {
namespace {

bool ReadInteger(const tTJSVariant* value, tjs_int64& result) {
    if (!value || value->Type() == tvtObject || value->Type() == tvtOctet) return false;
    if (value->Type() == tvtInteger) {
        result = value->AsInteger();
        return true;
    }

    tTJSVariant number;
    value->AsNumber(number);
    if (number.Type() == tvtReal) {
        const auto real = number.AsReal();
        if (!(real >= -0x1p63 && real < 0x1p63)) return false;
    }
    result = number.AsInteger();
    return true;
}

bool IsName(const tjs_char* actual, const tjs_char* expected) {
    return actual && TJS_strcmp(actual, expected) == 0;
}

class ModelByteView final : public tTJSDispatch {
public:
    explicit ModelByteView(std::vector<std::uint8_t>& bytes) : bytes_(&bytes) {}

    void Close() noexcept { bytes_ = nullptr; }

    tjs_error TJS_INTF_METHOD IsValid(tjs_uint32, const tjs_char*, tjs_uint32*,
                                     iTJSDispatch2*) override {
        return bytes_ ? TJS_S_TRUE : TJS_S_FALSE;
    }

    tjs_error TJS_INTF_METHOD Invalidate(tjs_uint32, const tjs_char* name, tjs_uint32*,
                                        iTJSDispatch2*) override {
        if (name) return TJS_E_MEMBERNOTFOUND;
        Close();
        return TJS_S_OK;
    }

    tjs_error TJS_INTF_METHOD GetCount(tjs_int* result, const tjs_char* name, tjs_uint32*,
                                      iTJSDispatch2*) override {
        if (!bytes_) return TJS_E_INVALIDOBJECT;
        if (name) return TJS_E_MEMBERNOTFOUND;
        if (!result) return TJS_E_INVALIDPARAM;
        *result = static_cast<tjs_int>(bytes_->size());
        return TJS_S_OK;
    }

    tjs_error TJS_INTF_METHOD PropGet(tjs_uint32, const tjs_char* name, tjs_uint32*,
                                     tTJSVariant* result, iTJSDispatch2*) override {
        if (!bytes_) return TJS_E_INVALIDOBJECT;
        if (!result) return TJS_E_INVALIDPARAM;
        if (IsName(name, TJS_W("ptr"))) *result = position_;
        else if (IsName(name, TJS_W("count"))) *result = Length();
        else return TJS_E_MEMBERNOTFOUND;
        return TJS_S_OK;
    }

    tjs_error TJS_INTF_METHOD PropSet(tjs_uint32, const tjs_char* name, tjs_uint32*,
                                     const tTJSVariant* param, iTJSDispatch2*) override {
        if (!bytes_) return TJS_E_INVALIDOBJECT;
        if (!IsName(name, TJS_W("ptr"))) return TJS_E_MEMBERNOTFOUND;
        tjs_int64 position;
        if (!ReadInteger(param, position) || position < 0 || position > Length())
            return TJS_E_INVALIDPARAM;
        position_ = position;
        return TJS_S_OK;
    }

    tjs_error TJS_INTF_METHOD PropGetByNum(tjs_uint32, tjs_int index, tTJSVariant* result,
                                          iTJSDispatch2*) override {
        if (!bytes_) return TJS_E_INVALIDOBJECT;
        if (!result) return TJS_E_INVALIDPARAM;
        std::size_t offset;
        if (!Resolve(index, 1, offset)) return TJS_E_MEMBERNOTFOUND;
        *result = static_cast<tjs_int>((*bytes_)[offset]);
        return TJS_S_OK;
    }

    tjs_error TJS_INTF_METHOD PropSetByNum(tjs_uint32, tjs_int index, const tTJSVariant* param,
                                          iTJSDispatch2*) override {
        if (!bytes_) return TJS_E_INVALIDOBJECT;
        std::size_t offset;
        if (!Resolve(index, 1, offset)) return TJS_E_MEMBERNOTFOUND;
        tjs_int64 value;
        if (!ReadInteger(param, value)) return TJS_E_INVALIDPARAM;
        (*bytes_)[offset] = static_cast<std::uint8_t>(value);
        return TJS_S_OK;
    }

    tjs_error TJS_INTF_METHOD Operation(tjs_uint32 flag, const tjs_char* name, tjs_uint32*,
                                       tTJSVariant* result, const tTJSVariant* param,
                                       iTJSDispatch2*) override {
        if (!bytes_) return TJS_E_INVALIDOBJECT;
        if (name && !IsName(name, TJS_W("ptr"))) return TJS_E_MEMBERNOTFOUND;
        tjs_int64 delta;
        switch (flag & TJS_OP_MASK) {
            case TJS_OP_INC: delta = 1; break;
            case TJS_OP_DEC: delta = -1; break;
            case TJS_OP_ADD:
                if (!ReadInteger(param, delta)) return TJS_E_INVALIDPARAM;
                break;
            case TJS_OP_SUB:
                if (!ReadInteger(param, delta) || delta == std::numeric_limits<tjs_int64>::min())
                    return TJS_E_INVALIDPARAM;
                delta = -delta;
                break;
            default: return TJS_E_NOTIMPL;
        }
        std::size_t offset;
        if (!Resolve(delta, 0, offset)) return TJS_E_INVALIDPARAM;
        position_ = static_cast<tjs_int64>(offset);
        if (result) *result = position_;
        return TJS_S_OK;
    }

    tjs_error TJS_INTF_METHOD OperationByNum(tjs_uint32 flag, tjs_int index,
                                            tTJSVariant* result, const tTJSVariant* param,
                                            iTJSDispatch2*) override {
        if (!bytes_) return TJS_E_INVALIDOBJECT;
        std::size_t offset;
        if (!Resolve(index, 1, offset)) return TJS_E_MEMBERNOTFOUND;

        const auto op = flag & TJS_OP_MASK;
        tjs_int64 raw = 0;
        if (op != TJS_OP_INC && op != TJS_OP_DEC && !ReadInteger(param, raw))
            return TJS_E_INVALIDPARAM;
        if ((op == TJS_OP_SAL || op == TJS_OP_SAR || op == TJS_OP_SR) && (raw < 0 || raw >= 32))
            return TJS_E_INVALIDPARAM;

        const int operand = static_cast<std::uint8_t>(raw);
        int value = (*bytes_)[offset];
        switch (op) {
            case TJS_OP_BAND: value &= operand; break;
            case TJS_OP_BOR: value |= operand; break;
            case TJS_OP_BXOR: value ^= operand; break;
            case TJS_OP_ADD: value += operand; break;
            case TJS_OP_SUB: value -= operand; break;
            case TJS_OP_MUL: value *= operand; break;
            case TJS_OP_DIV:
                if (!operand) return TJS_E_INVALIDPARAM;
                value /= operand < 128 ? operand : operand - 256;
                break;
            case TJS_OP_IDIV:
                if (!operand) return TJS_E_INVALIDPARAM;
                value /= operand;
                break;
            case TJS_OP_MOD:
                if (!operand) return TJS_E_INVALIDPARAM;
                value %= operand;
                break;
            case TJS_OP_LOR: value = value || operand; break;
            case TJS_OP_LAND: value = value && operand; break;
            case TJS_OP_SAL:
                value = static_cast<std::uint8_t>(static_cast<std::uint32_t>(value) << operand);
                break;
            case TJS_OP_SAR:
            case TJS_OP_SR: value >>= operand; break;
            case TJS_OP_INC: ++value; break;
            case TJS_OP_DEC: --value; break;
            default: return TJS_E_NOTIMPL;
        }
        const auto byte = static_cast<std::uint8_t>(value);
        (*bytes_)[offset] = byte;
        if (result) *result = static_cast<tjs_int>(byte);
        return TJS_S_OK;
    }

    tjs_error TJS_INTF_METHOD FuncCall(tjs_uint32, const tjs_char* name, tjs_uint32*,
                                      tTJSVariant* result, tjs_int count,
                                      tTJSVariant** param, iTJSDispatch2*) override {
        if (!bytes_) return TJS_E_INVALIDOBJECT;
        const bool xor_bytes = IsName(name, TJS_W("xor"));
        if (!xor_bytes && !IsName(name, TJS_W("add"))) return TJS_E_MEMBERNOTFOUND;
        if (!param || count < 3) return TJS_E_BADPARAMCOUNT;

        tjs_int64 start, length, value;
        std::size_t offset;
        if (!ReadInteger(param[0], start) || !ReadInteger(param[1], length) ||
            !ReadInteger(param[2], value) || !Resolve(start, length, offset))
            return TJS_E_INVALIDPARAM;
        const auto operand = static_cast<std::uint8_t>(value);
        const auto end = offset + static_cast<std::size_t>(length);
        if (xor_bytes) {
            for (; offset < end; ++offset) (*bytes_)[offset] ^= operand;
        } else {
            for (; offset < end; ++offset) (*bytes_)[offset] += operand;
        }
        if (result) result->Clear();
        return TJS_S_OK;
    }

private:
    tjs_int64 Length() const noexcept { return static_cast<tjs_int64>(bytes_->size()); }

    bool Resolve(tjs_int64 relative, tjs_int64 count, std::size_t& offset) const noexcept {
        const auto length = Length();
        if (relative < -position_ || relative > length - position_) return false;
        const auto start = position_ + relative;
        if (count < 0 || count > length - start) return false;
        offset = static_cast<std::size_t>(start);
        return true;
    }

    std::vector<std::uint8_t>* bytes_;
    tjs_int64 position_ = 0;
};

void CloseView(ModelByteView* view) {
    view->Close();
    view->Release();
}

} // namespace

tjs_error ApplyModelCallback(const tTJSVariant& callback, std::vector<std::uint8_t>& bytes) {
    if (callback.Type() == tvtVoid) return TJS_S_OK;
    if (callback.Type() != tvtObject) return TJS_E_INVALIDTYPE;
    if (bytes.size() > static_cast<std::size_t>(std::numeric_limits<tjs_int>::max()))
        return TJS_E_INVALIDPARAM;

    // A callback may replace its own registration while it runs.
    const tTJSVariant callable(callback);
    const auto& closure = callable.AsObjectClosureNoAddRef();
    if (!closure.Object) return TJS_E_INVALIDOBJECT;

    std::unique_ptr<ModelByteView, decltype(&CloseView)> view(new ModelByteView(bytes), CloseView);
    tTJSVariant buffer(view.get(), view.get());
    tTJSVariant length(static_cast<tjs_int64>(bytes.size()));
    tTJSVariant* args[] = {&buffer, &length};
    return closure.FuncCall(0, nullptr, nullptr, nullptr, 2, args, nullptr);
}

} // namespace host
} // namespace emoteplayer

#endif
