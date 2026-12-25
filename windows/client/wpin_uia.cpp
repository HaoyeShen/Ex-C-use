#include "wpin_uia.hpp"
#include "wpin_password_guard.hpp"
#include "wpin_capture_apartment.hpp"

#ifdef _WIN32

#include <oleauto.h>
#include <uiautomation.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <initializer_list>

using Microsoft::WRL::ComPtr;

namespace wpin::client {
namespace {

std::atomic<uint64_t> g_table_seq{1};

std::string bstr_to_utf8(BSTR b) {
    if (!b) return {};
    const UINT wlen = SysStringLen(b);
    if (wlen == 0) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, b, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, b, static_cast<int>(wlen), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string map_control_type(CONTROLTYPEID ct) {
    switch (ct) {
        case UIA_ButtonControlTypeId: return "AXButton";
        case UIA_CheckBoxControlTypeId: return "AXCheckBox";
        case UIA_ComboBoxControlTypeId: return "AXComboBox";
        case UIA_EditControlTypeId: return "AXTextField";
        case UIA_HyperlinkControlTypeId: return "AXLink";
        case UIA_ListItemControlTypeId: return "AXRow";
        case UIA_MenuItemControlTypeId: return "AXMenuItem";
        case UIA_RadioButtonControlTypeId: return "AXRadioButton";
        case UIA_SliderControlTypeId: return "AXSlider";
        case UIA_TabItemControlTypeId: return "AXTab";
        case UIA_TextControlTypeId: return "AXStaticText";
        case UIA_DocumentControlTypeId: return "AXTextArea";
        default: return "AXGroup";
    }
}

IUIAutomation* uia_instance() {
    thread_local ComPtr<IUIAutomation> uia;
    if (!uia) {
        if (!capture_detail::capture_worker_in_mta) CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.GetAddressOf()));
    }
    return uia.Get();
}

struct EnumChildCtx {
    HWND root = nullptr;
    RECT root_rect{};
    std::vector<MaskRect>* masks = nullptr;
    std::vector<NativeControl>* controls = nullptr;
    bool has_password = false;
    int max_items = 200;
    bool mask_scan_failed = false;
};

BOOL CALLBACK child_enum_proc(HWND child, LPARAM lparam) {
    auto* ctx = reinterpret_cast<EnumChildCtx*>(lparam);
    if (!IsWindowVisible(child)) return TRUE;
    RECT cr{};
    if (!GetWindowRect(child, &cr)) {
        if (ctx->masks) ctx->mask_scan_failed = true;
        return TRUE;
    }
    const int x = cr.left - ctx->root_rect.left;
    const int y = cr.top - ctx->root_rect.top;
    const int w = cr.right - cr.left;
    const int h = cr.bottom - cr.top;
    if (w <= 0 || h <= 0) return TRUE;

    wchar_t cls[128]{};
    if (GetClassNameW(child, cls, static_cast<int>(std::size(cls))) == 0 && ctx->masks)
        ctx->mask_scan_failed = true;
    const bool is_edit = (_wcsicmp(cls, L"Edit") == 0 || wcsstr(cls, L"RichEdit") != nullptr);
    const bool needs_control = ctx->controls && static_cast<int>(ctx->controls->size()) < ctx->max_items;
    const bool is_button = needs_control && _wcsicmp(cls, L"Button") == 0;
    const LONG_PTR style = is_edit || is_button ? GetWindowLongPtrW(child, GWL_STYLE) : 0;
    const bool is_pw = is_edit && ((style & ES_PASSWORD) != 0);
    if (is_pw) {
        ctx->has_password = true;
        if (ctx->masks) ctx->masks->push_back({x, y, w, h});
    }
    if (needs_control) {
        NativeControl nc;
        nc.n = static_cast<int>(ctx->controls->size()) + 1;
        nc.id = "hwnd_" + std::to_string(reinterpret_cast<uintptr_t>(child));
        nc.password = is_pw;
        nc.enabled = IsWindowEnabled(child) != FALSE;
        nc.x = x;
        nc.y = y;
        nc.w = w;
        nc.h = h;
        nc.control_hwnd = child;
        if (is_pw) {
            nc.role = "AXSecureTextField";
        } else if (is_edit) {
            nc.role = "AXTextField";
        } else if (is_button) {
            const LONG_PTR bt = style & BS_TYPEMASK;
            nc.role = (bt == BS_CHECKBOX || bt == BS_AUTOCHECKBOX) ? "AXCheckBox"
                    : (bt == BS_RADIOBUTTON || bt == BS_AUTORADIOBUTTON) ? "AXRadioButton"
                                                                         : "AXButton";
        } else if (_wcsicmp(cls, L"ComboBox") == 0) {
            nc.role = "AXComboBox";
        } else if (_wcsicmp(cls, L"Static") == 0) {
            nc.role = "AXStaticText";
        } else {
            return TRUE;
        }
        if (!is_pw) {
            wchar_t txt[256]{};
            GetWindowTextW(child, txt, static_cast<int>(std::size(txt)));
            const int n = WideCharToMultiByte(CP_UTF8, 0, txt, -1, nullptr, 0, nullptr, nullptr);
            if (n > 1) {
                std::string s(static_cast<size_t>(n - 1), '\0');
                WideCharToMultiByte(CP_UTF8, 0, txt, -1, s.data(), n - 1, nullptr, nullptr);
                nc.title = std::move(s);
            }
        }
        ctx->controls->push_back(std::move(nc));
    }
    return TRUE;
}

struct PasswordScan {
    const char* error = nullptr;
    bool retry_live = false;
};

PasswordScan read_password_rects(IUIAutomationElementArray* found, const RECT& window,
                                 std::vector<MaskRect>& masks, bool cached) {
    int len = 0;
    if (FAILED(found->get_Length(&len))) return {"uia_password_scan_incomplete", cached};
    if (len < 0 || len > 512) return {"uia_password_scan_incomplete"};
    for (int i = 0; i < len; ++i) {
        ComPtr<IUIAutomationElement> el;
        if (FAILED(found->GetElement(i, el.GetAddressOf())) || !el)
            return {"uia_password_scan_changed", cached};
        RECT bounds{};
        const auto bounds_hr = cached ? el->get_CachedBoundingRectangle(&bounds)
                                      : el->get_CurrentBoundingRectangle(&bounds);
        if (FAILED(bounds_hr)) return {"uia_password_rect_failed", cached};
        const int w = bounds.right - bounds.left, h = bounds.bottom - bounds.top;
        if (w <= 0 || h <= 0) {
            BOOL offscreen = FALSE;
            const auto offscreen_hr = cached ? el->get_CachedIsOffscreen(&offscreen)
                                             : el->get_CurrentIsOffscreen(&offscreen);
            if (FAILED(offscreen_hr)) return {"uia_password_rect_unavailable", cached};
            if (!offscreen) return {"uia_password_rect_unavailable"};
        } else {
            masks.push_back({bounds.left - window.left, bounds.top - window.top, w, h});
        }
    }
    return {};
}

ComPtr<IUIAutomationCacheRequest> element_cache_request(IUIAutomation* uia, AutomationElementMode mode,
                                                        std::initializer_list<PROPERTYID> properties) {
    ComPtr<IUIAutomationCacheRequest> cache;
    ComPtr<IUIAutomationCondition> raw_view;
    if (FAILED(uia->CreateCacheRequest(cache.GetAddressOf())) || !cache ||
        FAILED(uia->get_RawViewCondition(raw_view.GetAddressOf())) || !raw_view ||
        FAILED(cache->put_TreeFilter(raw_view.Get())) || FAILED(cache->put_TreeScope(TreeScope_Element)) ||
        FAILED(cache->put_AutomationElementMode(mode))) return {};
    for (const auto property : properties) {
        if (FAILED(cache->AddProperty(property))) return {};
    }
    return cache;
}

IUIAutomationCondition* password_condition(IUIAutomation* uia) {
    // This descriptor belongs to the thread-local UIA instance and holds no elements.
    thread_local ComPtr<IUIAutomationCondition> condition;
    if (!condition) {
        VARIANT value{};
        value.vt = VT_BOOL;
        value.boolVal = VARIANT_TRUE;
        ComPtr<IUIAutomationCondition> next;
        if (FAILED(uia->CreatePropertyCondition(UIA_IsPasswordPropertyId, value, next.GetAddressOf())))
            return nullptr;
        condition = std::move(next);
    }
    return condition.Get();
}

const char* read_password_root(IUIAutomation* uia, HWND hwnd, ComPtr<IUIAutomationElement>& root,
                               BOOL& is_password, std::string& provider_desc) {
    provider_desc.clear();
    // Keep a full reference in the returned snapshot so it can search descendants.
    thread_local ComPtr<IUIAutomationCacheRequest> request;
    if (!request) {
        request = element_cache_request(uia, AutomationElementMode_Full,
                                        {UIA_IsPasswordPropertyId, UIA_ProviderDescriptionPropertyId});
    }
    if (request) {
        ComPtr<IUIAutomationElement> snapshot;
        if (SUCCEEDED(uia->ElementFromHandleBuildCache(hwnd, request.Get(), snapshot.GetAddressOf())) && snapshot) {
            VARIANT value{};
            // Match get_CurrentIsPassword: UIA may provide its normal default.
            const auto hr = snapshot->GetCachedPropertyValueEx(UIA_IsPasswordPropertyId, FALSE, &value);
            const bool valid = SUCCEEDED(hr) && value.vt == VT_BOOL &&
                               (value.boolVal == VARIANT_TRUE || value.boolVal == VARIANT_FALSE);
            if (valid) is_password = value.boolVal == VARIANT_TRUE;
            VariantClear(&value);
            if (valid) {
                BSTR bdesc = nullptr;
                if (SUCCEEDED(snapshot->get_CachedProviderDescription(&bdesc)) && bdesc) {
                    provider_desc = bstr_to_utf8(bdesc);
                    SysFreeString(bdesc);
                }
                if (provider_desc.empty() && SUCCEEDED(snapshot->get_CurrentProviderDescription(&bdesc)) && bdesc) {
                    provider_desc = bstr_to_utf8(bdesc);
                    SysFreeString(bdesc);
                }
                root = std::move(snapshot);
                return nullptr;
            }
        }
    }
    if (FAILED(uia->ElementFromHandle(hwnd, root.GetAddressOf())) || !root) return "uia_element_failed";
    if (FAILED(root->get_CurrentIsPassword(&is_password))) return "uia_password_property_failed";
    return nullptr;
}

ComPtr<IUIAutomationElementArray> password_snapshot(IUIAutomation* uia, IUIAutomationElement* root,
                                                   IUIAutomationCondition* condition) {
    thread_local ComPtr<IUIAutomationCacheRequest> cache;
    if (!cache) {
        cache = element_cache_request(uia, AutomationElementMode_None,
                                     {UIA_BoundingRectanglePropertyId, UIA_IsOffscreenPropertyId});
    }
    ComPtr<IUIAutomationElementArray> found;
    if (!cache || FAILED(root->FindAllBuildCache(TreeScope_Descendants, condition, cache.Get(), found.GetAddressOf()))) {
        return {};
    }
    return found;
}

}  // namespace

bool find_password_masks(HWND hwnd, std::vector<MaskRect>& out_rects, std::string& out_error) {
    out_rects.clear();
    out_error.clear();
    if (!hwnd || !IsWindow(hwnd)) {
        out_error = "invalid_hwnd";
        return false;
    }
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) {
        out_error = "window_rect_failed";
        return false;
    }

    const auto fail = [&](const char* error) {
        uia_guard::invalidate_window(hwnd);
        out_rects.clear();
        out_error = error;
        return false;
    };
    uia_guard::WindowScanState guard_state;
    if (uia_guard::try_fast_password_masks(hwnd, guard_state, out_rects)) {
        RECT after{};
        if (!GetWindowRect(hwnd, &after) || !EqualRect(&wr, &after) || !EqualRect(&wr, &guard_state.wr))
            return fail("window_geometry_changed");
        return true;
    }

    EnumChildCtx ctx{hwnd, wr, &out_rects, nullptr, false, 0};
    EnumChildWindows(hwnd, child_enum_proc, reinterpret_cast<LPARAM>(&ctx));
    if (ctx.mask_scan_failed) return fail("native_mask_scan_failed");

    IUIAutomation* uia = uia_instance();
    if (!uia) return fail("uia_unavailable");
    ComPtr<IUIAutomationElement> root;
    BOOL root_password = FALSE;
    std::string provider_desc;
    if (const auto* reason = read_password_root(uia, hwnd, root, root_password, provider_desc)) return fail(reason);
    if (root_password) out_rects.push_back({0, 0, wr.right - wr.left, wr.bottom - wr.top});

    auto* cond = password_condition(uia);
    if (!cond) return fail("uia_password_condition_failed");
    const auto native_count = out_rects.size();
    PasswordScan result{"uia_password_scan_failed", true};
    if (const auto snapshot = password_snapshot(uia, root.Get(), cond)) {
        result = read_password_rects(snapshot.Get(), wr, out_rects, true);
    }
    if (result.retry_live) {
        // A failed cached read is not an empty password set. Start the original full
        // search again and discard everything from the incomplete snapshot.
        out_rects.resize(native_count);
        ComPtr<IUIAutomationElementArray> found;
        if (FAILED(root->FindAll(TreeScope_Descendants, cond, found.GetAddressOf())) || !found)
            return fail("uia_password_scan_failed");
        result = read_password_rects(found.Get(), wr, out_rects, false);
    }
    if (result.error) return fail(result.error);
    RECT after{};
    if (!GetWindowRect(hwnd, &after) || !EqualRect(&wr, &after)) return fail("window_geometry_changed");
    uia_guard::record_verified_scan(guard_state, provider_desc, root_password != FALSE, out_rects);
    return true;
}

ControlSnapshot query_controls(HWND hwnd, int max_items) {
    ControlSnapshot snap;
    snap.hwnd = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(hwnd));
    snap.table_id = "tbl_w_" + std::to_string(g_table_seq.fetch_add(1));
    if (!hwnd || !IsWindow(hwnd)) {
        snap.error = "window_closed";
        return snap;
    }
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) {
        snap.error = "window_rect_failed";
        return snap;
    }

    // Collect UIA controls first (covers Win32, WinForms, WPF, Chrome/Edge, Electron).
    if (IUIAutomation* uia = uia_instance()) {
        ComPtr<IUIAutomationElement> root;
        if (SUCCEEDED(uia->ElementFromHandle(hwnd, root.GetAddressOf())) && root) {
            ComPtr<IUIAutomationCondition> cond;
            if (SUCCEEDED(uia->CreateTrueCondition(cond.GetAddressOf())) && cond) {
                ComPtr<IUIAutomationElementArray> arr;
                if (SUCCEEDED(root->FindAll(TreeScope_Descendants, cond.Get(), arr.GetAddressOf())) && arr) {
                    int len = 0;
                    arr->get_Length(&len);
                    snap.inspection_ok = true;
                    for (int i = 0; i < len && static_cast<int>(snap.controls.size()) < max_items; ++i) {
                        ComPtr<IUIAutomationElement> el;
                        if (FAILED(arr->GetElement(i, el.GetAddressOf())) || !el) continue;
                        BOOL offscreen = FALSE;
                        el->get_CurrentIsOffscreen(&offscreen);
                        if (offscreen) continue;
                        RECT er{};
                        if (FAILED(el->get_CurrentBoundingRectangle(&er))) continue;
                        const int ew = er.right - er.left;
                        const int eh = er.bottom - er.top;
                        if (ew < 4 || eh < 4) continue;

                        BOOL is_pw = FALSE;
                        el->get_CurrentIsPassword(&is_pw);
                        CONTROLTYPEID ct = 0;
                        el->get_CurrentControlType(&ct);
                        BOOL en = TRUE;
                        el->get_CurrentIsEnabled(&en);
                        UIA_HWND nhwnd = nullptr;
                        el->get_CurrentNativeWindowHandle(&nhwnd);

                        NativeControl nc;
                        nc.n = static_cast<int>(snap.controls.size()) + 1;
                        nc.password = (is_pw != FALSE);
                        if (nc.password) snap.has_password_field = true;
                        nc.role = nc.password ? "AXSecureTextField" : map_control_type(ct);
                        nc.enabled = (en != FALSE);
                        nc.x = er.left - wr.left;
                        nc.y = er.top - wr.top;
                        nc.w = ew;
                        nc.h = eh;
                        nc.control_hwnd = reinterpret_cast<HWND>(nhwnd);

                        BSTR aid = nullptr;
                        if (SUCCEEDED(el->get_CurrentAutomationId(&aid)) && aid) {
                            nc.id = bstr_to_utf8(aid);
                            SysFreeString(aid);
                        }
                        if (nc.id.empty()) nc.id = nc.role + ":" + std::to_string(nc.n);
                        if (!nc.password) {
                            BSTR nm = nullptr;
                            if (SUCCEEDED(el->get_CurrentName(&nm)) && nm) {
                                nc.title = bstr_to_utf8(nm);
                                SysFreeString(nm);
                            }
                        }
                        // Skip noisy nameless container groups.
                        if (nc.role == "AXGroup" && nc.title.empty() && !nc.password) continue;
                        snap.controls.push_back(std::move(nc));
                    }
                }
            }
        }
    }

    // Fallback to Win32 child enumeration if UIA returned nothing (e.g. classic Win32 dialogs).
    if (snap.controls.empty()) {
        EnumChildCtx ctx{hwnd, wr, nullptr, &snap.controls, snap.has_password_field, max_items};
        EnumChildWindows(hwnd, child_enum_proc, reinterpret_cast<LPARAM>(&ctx));
        snap.has_password_field = ctx.has_password;
        if (!snap.controls.empty()) snap.inspection_ok = true;
    }

    // Mirror macOS AXSecureTextField security rule: when a password field exists, redact entire table!
    if (snap.has_password_field) {
        snap.controls.clear();
        snap.error = "password_field_present";
    }
    return snap;
}

bool background_press_control(HWND root_hwnd, const NativeControl& ctrl, std::string& out_detail) {
    if (!root_hwnd || !IsWindow(root_hwnd)) {
        out_detail = "stale_target: window closed";
        return false;
    }
    if (ctrl.password) {
        out_detail = "refused: password field";
        return false;
    }
    if (!ctrl.enabled) {
        out_detail = "refused: control disabled";
        return false;
    }
    // 1. Direct Win32 child BM_CLICK (instant, zero focus steal!)
    if (ctrl.control_hwnd && IsWindow(ctrl.control_hwnd)) {
        wchar_t cls[64]{};
        GetClassNameW(ctrl.control_hwnd, cls, static_cast<int>(std::size(cls)));
        if (_wcsicmp(cls, L"Button") == 0) {
            SendMessageW(ctrl.control_hwnd, BM_CLICK, 0, 0);
            out_detail = "bm_click";
            return true;
        }
    }
    // 2. UIAutomation InvokePattern / TogglePattern / SelectionItemPattern (true background!)
    if (IUIAutomation* uia = uia_instance()) {
        RECT wr{};
        GetWindowRect(root_hwnd, &wr);
        POINT pt{wr.left + ctrl.x + ctrl.w / 2, wr.top + ctrl.y + ctrl.h / 2};
        ComPtr<IUIAutomationElement> el;
        if (SUCCEEDED(uia->ElementFromPoint(pt, el.GetAddressOf())) && el) {
            ComPtr<IUIAutomationInvokePattern> inv;
            if (SUCCEEDED(el->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(inv.GetAddressOf()))) && inv) {
                if (SUCCEEDED(inv->Invoke())) {
                    out_detail = "uia_invoke";
                    return true;
                }
            }
            ComPtr<IUIAutomationTogglePattern> tog;
            if (SUCCEEDED(el->GetCurrentPatternAs(UIA_TogglePatternId, IID_PPV_ARGS(tog.GetAddressOf()))) && tog) {
                if (SUCCEEDED(tog->Toggle())) {
                    out_detail = "uia_toggle";
                    return true;
                }
            }
            ComPtr<IUIAutomationSelectionItemPattern> sel;
            if (SUCCEEDED(el->GetCurrentPatternAs(UIA_SelectionItemPatternId, IID_PPV_ARGS(sel.GetAddressOf()))) &&
                sel) {
                if (SUCCEEDED(sel->Select())) {
                    out_detail = "uia_select";
                    return true;
                }
            }
        }
    }
    out_detail = "unsupported_background_control";
    return false;
}

bool background_focus_control(HWND root_hwnd, const NativeControl& ctrl, std::string& out_detail) {
    if (!root_hwnd || !IsWindow(root_hwnd) || ctrl.password || !ctrl.enabled) {
        out_detail = "refused";
        return false;
    }
    if (ctrl.control_hwnd && IsWindow(ctrl.control_hwnd)) {
        PostMessageW(ctrl.control_hwnd, WM_SETFOCUS, 0, 0);
        out_detail = "post_setfocus";
        return true;
    }
    out_detail = "unsupported_background_focus";
    return false;
}

bool background_type_control(HWND root_hwnd, const NativeControl& ctrl, const std::string& utf8,
                             std::string& out_detail) {
    if (!root_hwnd || !IsWindow(root_hwnd)) {
        out_detail = "stale_target: window closed";
        return false;
    }
    if (ctrl.password) {
        out_detail = "refused: password field";
        return false;
    }
    if (!ctrl.enabled) {
        out_detail = "refused: control disabled";
        return false;
    }
    const std::wstring w = utf8_to_wide(utf8);
    if (ctrl.control_hwnd && IsWindow(ctrl.control_hwnd)) {
        wchar_t cls[64]{};
        GetClassNameW(ctrl.control_hwnd, cls, static_cast<int>(std::size(cls)));
        if (_wcsicmp(cls, L"Edit") == 0 || wcsstr(cls, L"RichEdit") != nullptr) {
            SendMessageW(ctrl.control_hwnd, EM_SETSEL, 0, -1);
            SendMessageW(ctrl.control_hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(w.c_str()));
            out_detail = "em_replacesel";
            return true;
        }
    }
    if (IUIAutomation* uia = uia_instance()) {
        RECT wr{};
        GetWindowRect(root_hwnd, &wr);
        POINT pt{wr.left + ctrl.x + ctrl.w / 2, wr.top + ctrl.y + ctrl.h / 2};
        ComPtr<IUIAutomationElement> el;
        if (SUCCEEDED(uia->ElementFromPoint(pt, el.GetAddressOf())) && el) {
            ComPtr<IUIAutomationValuePattern> vp;
            if (SUCCEEDED(el->GetCurrentPatternAs(UIA_ValuePatternId, IID_PPV_ARGS(vp.GetAddressOf()))) && vp) {
                BSTR b = SysAllocStringLen(w.data(), static_cast<UINT>(w.size()));
                const HRESULT hr = vp->SetValue(b);
                SysFreeString(b);
                if (SUCCEEDED(hr)) {
                    out_detail = "uia_set_value";
                    return true;
                }
            }
        }
    }
    out_detail = "unsupported_background_type";
    return false;
}

}  // namespace wpin::client

#endif
