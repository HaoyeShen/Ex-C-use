constexpr int kCatalogSearchId = 551;
constexpr int kCatalogRefreshId = 552;
constexpr int kCatalogListId = 553;
constexpr int kCatalogWidth = 486;
constexpr int kCatalogHeight = 366;

void cancel_catalog_request(ModelCatalogUi& catalog) {
    if (catalog.cancellation) catalog.cancellation->store(true);
    catalog.cancellation.reset();
    ++catalog.generation;
    catalog.loading = false;
    std::lock_guard lock(catalog.work.mutex);
    catalog.work.pending.reset();
    catalog.work.result.reset();
}

void close_model_catalog(AppState& s) {
    auto& catalog = s.model_catalog;
    cancel_catalog_request(catalog);
    if (const auto hwnd = std::exchange(catalog.hwnd, nullptr)) DestroyWindow(hwnd);
    if (const auto font = std::exchange(catalog.font, nullptr)) DeleteObject(font);
    catalog.destination_label = catalog.search = catalog.refresh = nullptr;
    catalog.list = catalog.status = catalog.choose = catalog.close = nullptr;
    catalog.provider = -1;
    catalog.requested = false;
    catalog.models.clear();
}

void shutdown_model_catalog(AppState& s) {
    close_model_catalog(s);
    auto& catalog = s.model_catalog;
    {
        std::lock_guard lock(catalog.work.mutex);
        catalog.work.exiting = true;
    }
    catalog.work.wake.notify_all();
    if (catalog.worker.joinable()) catalog.worker.join();
}

void catalog_worker(ModelCatalogWork& work) {
    for (;;) {
        std::unique_lock lock(work.mutex);
        work.wake.wait(lock, [&] { return work.exiting || work.pending.has_value(); });
        if (work.exiting) return;
        auto job = std::move(*work.pending);
        work.pending.reset();
        lock.unlock();

        ModelCatalogResult result{};
        result.status = ModelCatalogStatus::Unavailable;
        try {
            const bool approved = !job.cancelled->load() &&
                model_catalog_destination(job.provider) == job.destination;
            if (approved && !job.cancelled->load()) result = query_model_catalog(job.provider, job.cancelled.get());
            else result.status = ModelCatalogStatus::UnsafeAddress;
        } catch (...) {
            // Never transcribe transport errors or response content into the UI.
        }

        lock.lock();
        if (!work.exiting && !job.cancelled->load()) {
            work.result.emplace(job.generation, std::move(result));
        }
    }
}

std::wstring catalog_status(const ModelCatalogUi& catalog, size_t visible) {
    const auto lang = catalog.lang;
    if (catalog.loading) return lang == Lang::Zh ? L"正在查询模型目录…" : L"Loading model catalog…";
    if (catalog.destination.empty()) return lang == Lang::Zh ? L"此服务商没有可用的目录地址。"
                                                            : L"No usable catalog address for this provider.";
    if (!catalog.requested) return lang == Lang::Zh ? L"点击「读取目录」开始查询。"
                                                  : L"Select Load catalog to start.";
    switch (catalog.result_status) {
        case ModelCatalogStatus::Success:
            return visible ? std::to_wstring(visible) + (lang == Lang::Zh ? L" 个模型" : L" models")
                           : lang == Lang::Zh ? L"没有匹配的模型。" : L"No matching models.";
        case ModelCatalogStatus::Unsupported:
            return lang == Lang::Zh ? L"此服务商不支持读取目录。" : L"This provider has no supported catalog.";
        case ModelCatalogStatus::MissingKey:
            return lang == Lang::Zh ? L"请先保存此服务商的密钥。" : L"Save a key for this provider first.";
        case ModelCatalogStatus::UnsafeAddress:
            return lang == Lang::Zh ? L"目录地址不可用。请核对服务商设置。" : L"Catalog address unavailable. Check provider settings.";
        case ModelCatalogStatus::Unauthorized:
            return lang == Lang::Zh ? L"服务商拒绝访问。请检查当前密钥。" : L"Access denied. Check the provider key.";
        case ModelCatalogStatus::RateLimited:
            return lang == Lang::Zh ? L"服务商限制请求频率，请稍后刷新。" : L"Rate limited. Refresh later.";
        case ModelCatalogStatus::InvalidResponse:
            return lang == Lang::Zh ? L"未收到有效的模型目录。" : L"The provider returned an invalid catalog.";
        case ModelCatalogStatus::Cancelled:
            return lang == Lang::Zh ? L"查询已取消。" : L"Catalog request cancelled.";
        case ModelCatalogStatus::Unavailable:
            return lang == Lang::Zh ? L"目录暂时无法连接。" : L"The catalog is currently unavailable.";
    }
    return {};
}

bool catalog_search_match(std::wstring_view title, std::wstring_view search) {
    if (search.size() > title.size()) return false;
    if (search.empty()) return true;
    const auto size = static_cast<int>(search.size());
    for (size_t offset = 0; offset + search.size() <= title.size(); ++offset) {
        if (CompareStringOrdinal(title.data() + offset, size, search.data(), size, TRUE) == CSTR_EQUAL) return true;
    }
    return false;
}

std::wstring safe_catalog_model(std::string_view model) {
    if (model.empty() || model.size() > 512) return {};
    // Existing model preference and edit controls accept model IDs up to 128
    // UTF-16 code units. Control characters and directional overrides are not IDs.
    auto name = ecu::win::wide(model);
    if (name.size() > 128 || std::any_of(name.begin(), name.end(), [](wchar_t ch) {
        return ch < 0x20 || (ch >= 0x7F && ch <= 0x9F) || ch == 0x061C || ch == 0x200E || ch == 0x200F ||
               (ch >= 0x2028 && ch <= 0x202E) || (ch >= 0x2066 && ch <= 0x2069);
    })) return {};
    return name;
}

void show_catalog_results(AppState& s) {
    auto& catalog = s.model_catalog;
    std::wstring query;
    try { query = ecu::win::wide(field_text(catalog.search)); } catch (...) { return; }
    SendMessageW(catalog.list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(catalog.list, LB_RESETCONTENT, 0, 0);
    size_t visible = 0;
    for (size_t index = 0; index < catalog.models.size(); ++index) {
        const auto& model = catalog.models[index];
        const auto name = safe_catalog_model(model);
        if (name.empty() || !catalog_search_match(name, query)) continue;
        const auto row = SendMessageW(catalog.list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        if (row < 0) break;
        SendMessageW(catalog.list, LB_SETITEMDATA, static_cast<WPARAM>(row), static_cast<LPARAM>(index));
        if (model == s.model_name) SendMessageW(catalog.list, LB_SETCURSEL, static_cast<WPARAM>(row), 0);
        ++visible;
    }
    SendMessageW(catalog.list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(catalog.list, nullptr, TRUE);
    SetWindowTextW(catalog.status, catalog_status(catalog, visible).c_str());
    const bool selected = SendMessageW(catalog.list, LB_GETCURSEL, 0, 0) != LB_ERR;
    EnableWindow(catalog.choose, selected && !catalog.loading);
}

std::string catalog_destination(int provider) {
    if (provider < 0 || provider >= static_cast<int>(std::size(kProviders))) return {};
    try {
        return model_catalog_destination(kProviders[provider]);
    } catch (...) {
        return {};
    }
}

void show_catalog_destination(ModelCatalogUi& catalog) {
    std::wstring label;
    if (!catalog.destination.empty()) {
        label = catalog.lang == Lang::Zh ? L"仅查询此模型目录：" : L"Catalog queries go only to ";
        label += ecu::win::wide(catalog.destination);
    }
    SetWindowTextW(catalog.destination_label, label.c_str());
    EnableWindow(catalog.refresh, !catalog.destination.empty());
}

bool current_catalog(const AppState& s) {
    return s.model_catalog.hwnd && s.tab == Tab::Models && !s.active_display &&
           s.pending_confirm_id.empty() && s.model_catalog.provider == s.provider_idx;
}

void refresh_model_catalog(AppState& s) {
    auto& catalog = s.model_catalog;
    if (!current_catalog(s)) {
        close_model_catalog(s);
        return;
    }
    cancel_catalog_request(catalog);
    const auto destination = catalog_destination(catalog.provider);
    catalog.models.clear();
    if (destination != catalog.destination) {
        // Show the newly configured endpoint and require an additional click
        // before asking it for models.
        catalog.destination = destination;
        catalog.requested = false;
        show_catalog_destination(catalog);
        show_catalog_results(s);
        return;
    }
    if (catalog.destination.empty()) return;

    catalog.loading = catalog.requested = true;
    catalog.result_status = ModelCatalogStatus::Unavailable;
    SetWindowTextW(catalog.refresh, catalog.lang == Lang::Zh ? L"刷新" : L"Refresh");
    show_catalog_results(s);
    try {
        if (!catalog.worker.joinable()) catalog.worker = std::thread(catalog_worker, std::ref(catalog.work));
        catalog.cancellation = std::make_shared<std::atomic_bool>(false);
        {
            std::lock_guard lock(catalog.work.mutex);
            catalog.work.pending.emplace(ModelCatalogJob{
                catalog.generation, kProviders[catalog.provider], catalog.destination, catalog.cancellation});
        }
        catalog.work.wake.notify_one();
    } catch (...) {
        catalog.loading = false;
        catalog.result_status = ModelCatalogStatus::Unavailable;
        show_catalog_results(s);
    }
}

void poll_model_catalog(AppState& s) {
    auto& catalog = s.model_catalog;
    if (!catalog.hwnd) return;
    if (!current_catalog(s)) {
        close_model_catalog(s);
        return;
    }
    if (!catalog.loading) return;

    std::optional<std::pair<uint64_t, ModelCatalogResult>> done;
    {
        std::lock_guard lock(catalog.work.mutex);
        done.swap(catalog.work.result);
    }
    if (!done || done->first != catalog.generation) return;
    catalog.cancellation.reset();
    catalog.loading = false;
    auto& result = done->second;
    catalog.result_status = result.status;
    const auto current = catalog_destination(catalog.provider);
    if (current != catalog.destination ||
        (result.status == ModelCatalogStatus::Success && result.endpoint != catalog.destination)) {
        catalog.destination = current;
        catalog.requested = false;
        show_catalog_destination(catalog);
    } else if (result.status == ModelCatalogStatus::Success) {
        for (auto& model : result.models) {
            try {
                if (!safe_catalog_model(model).empty()) catalog.models.push_back(std::move(model));
            } catch (...) {}
            if (catalog.models.size() == 512) break;
        }
    }
    show_catalog_results(s);
}

void apply_catalog_model(AppState& s) {
    auto& catalog = s.model_catalog;
    if (!current_catalog(s) || catalog.loading || catalog.result_status != ModelCatalogStatus::Success) return;
    if (catalog_destination(catalog.provider) != catalog.destination) {
        close_model_catalog(s);
        return;
    }
    const auto row = SendMessageW(catalog.list, LB_GETCURSEL, 0, 0);
    if (row == LB_ERR) return;
    const auto index = SendMessageW(catalog.list, LB_GETITEMDATA, static_cast<WPARAM>(row), 0);
    if (index < 0 || static_cast<size_t>(index) >= catalog.models.size()) return;
    std::string chosen = catalog.models[static_cast<size_t>(index)];
    close_model_catalog(s);
    if (chosen != s.model_name) {
        stop_visual(s);
        s.model_name = std::move(chosen);
        set_field(s.model_edit, s.model_name);
        save_preferences(s);
    }
    render_main(s);
}

void layout_catalog(ModelCatalogUi& catalog, float scale) {
    const auto place = [&](HWND control, int x, int y, int w, int h) {
        MoveWindow(control, px(x, scale), px(y, scale), px(w, scale), px(h, scale), TRUE);
    };
    place(catalog.destination_label, 15, 11, 456, 43);
    place(catalog.search, 15, 59, 323, 29);
    place(catalog.refresh, 348, 59, 123, 29);
    place(catalog.list, 15, 99, 456, 192);
    place(catalog.status, 15, 300, 456, 23);
    place(catalog.close, 275, 330, 93, 27);
    place(catalog.choose, 378, 330, 93, 27);
    const HFONT old = std::exchange(catalog.font, ui_font(scale));
    for (HWND control : {catalog.destination_label, catalog.search, catalog.refresh, catalog.list,
                         catalog.status, catalog.close, catalog.choose}) {
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(catalog.font), TRUE);
    }
    if (old) DeleteObject(old);
}

LRESULT CALLBACK model_catalog_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        const auto* args = reinterpret_cast<const CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(args->lpCreateParams));
    }
    auto* s = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!s) return DefWindowProcW(hwnd, msg, wp, lp);
    auto& catalog = s->model_catalog;
    switch (msg) {
        case WM_COMMAND:
            if (catalog.hwnd != hwnd) break;
            switch (LOWORD(wp)) {
                case IDCANCEL: close_model_catalog(*s); return 0;
                case IDOK: apply_catalog_model(*s); return 0;
                case kCatalogRefreshId: refresh_model_catalog(*s); return 0;
                case kCatalogSearchId:
                    if (HIWORD(wp) == EN_CHANGE) show_catalog_results(*s);
                    return 0;
                case kCatalogListId:
                    if (HIWORD(wp) == LBN_DBLCLK) apply_catalog_model(*s);
                    else if (HIWORD(wp) == LBN_SELCHANGE) EnableWindow(catalog.choose, !catalog.loading);
                    return 0;
            }
            break;
        case WM_CLOSE:
            close_model_catalog(*s);
            return 0;
        case WM_DPICHANGED: {
            const auto* suggested = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
            layout_catalog(catalog, HIWORD(wp) / 96.0f);
            return 0;
        }
        case WM_DESTROY:
            if (catalog.hwnd == hwnd) {
                catalog.hwnd = nullptr;
                close_model_catalog(*s);
            }
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void open_model_catalog(AppState& s) {
    if (s.tab != Tab::Models || !s.pending_confirm_id.empty()) return;
    if (s.active_display) end_share(s);
    auto& c = s.model_catalog;
    if (current_catalog(s)) {
        ShowWindow(c.hwnd, SW_RESTORE);
        SetForegroundWindow(c.hwnd);
        return;
    }

    close_model_catalog(s);
    c.provider = s.provider_idx;
    c.lang = s.lang;
    c.destination = catalog_destination(c.provider);
    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSW host{};
    host.hInstance = module;
    host.lpfnWndProc = model_catalog_proc;
    host.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    host.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    host.lpszClassName = L"WingpinModelCatalog";
    RegisterClassW(&host);
    const DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    const DWORD ex_style = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    const auto scale = s.main_surf.dpi_scale();
    RECT bounds{0, 0, px(kCatalogWidth, scale), px(kCatalogHeight, scale)};
    AdjustWindowRectEx(&bounds, style, FALSE, ex_style);
    RECT parent{};
    GetWindowRect(s.main_hwnd, &parent);
    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    const auto monitor = MonitorFromWindow(s.main_hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO work{};
    work.cbSize = sizeof(work);
    int x = (parent.left + parent.right - width) / 2, y = (parent.top + parent.bottom - height) / 2;
    if (GetMonitorInfoW(monitor, &work)) {
        x = std::clamp(x, static_cast<int>(work.rcWork.left), std::max<int>(work.rcWork.left, work.rcWork.right - width));
        y = std::clamp(y, static_cast<int>(work.rcWork.top), std::max<int>(work.rcWork.top, work.rcWork.bottom - height));
    }
    const auto title = std::wstring(c.lang == Lang::Zh ? L"模型目录 · " : L"Model catalog · ") +
                       ecu::win::wide(kProviders[c.provider]);
    c.hwnd = CreateWindowExW(ex_style, host.lpszClassName, title.c_str(), style, x, y, width, height,
                            s.main_hwnd, nullptr, module, &s);
    if (!c.hwnd) return;
    const auto child = [&](const wchar_t* cls, const wchar_t* text, DWORD flags, int id, DWORD ex = 0) {
        return CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | flags, 0, 0, 0, 0,
                               c.hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), module, nullptr);
    };
    c.destination_label = child(L"STATIC", L"", SS_NOPREFIX, 0);
    c.search = child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, kCatalogSearchId, WS_EX_CLIENTEDGE);
    c.refresh = child(L"BUTTON", c.lang == Lang::Zh ? L"读取目录" : L"Load catalog", WS_TABSTOP, kCatalogRefreshId);
    c.list = child(L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
                   kCatalogListId, WS_EX_CLIENTEDGE);
    c.status = child(L"STATIC", L"", SS_NOPREFIX, 0);
    c.close = child(L"BUTTON", c.lang == Lang::Zh ? L"关闭" : L"Close", WS_TABSTOP, IDCANCEL);
    c.choose = child(L"BUTTON", c.lang == Lang::Zh ? L"使用此模型" : L"Use model", WS_TABSTOP, IDOK);
    if (!c.destination_label || !c.search || !c.refresh || !c.list || !c.status || !c.close || !c.choose) {
        close_model_catalog(s);
        return;
    }
    SendMessageW(c.search, EM_SETLIMITTEXT, 128, 0);
    SendMessageW(c.search, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(c.lang == Lang::Zh ? L"搜索模型" : L"Search models"));
    protect_window(c.hwnd);
    layout_catalog(c, scale);
    show_catalog_destination(c);
    show_catalog_results(s);
    ShowWindow(c.hwnd, SW_SHOW);
    SetForegroundWindow(c.hwnd);
    SetFocus(c.search);
}
