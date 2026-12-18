#include <windows.h>
#include <objbase.h>

#include <imgui.h>

#include <eg/editor/EditorPanels.hpp>
#include <eg/editor/StartupDiagnostics.hpp>
#include <eg/render/DiligentRenderer.hpp>

#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <system_error>

namespace {

// Script host files sit next to the executable (copied there by the build). A bundled
// "python" folder, when present, is the Python runtime; otherwise the interpreter that the
// build was configured with is used (development builds).
eg::ScriptRuntimeConfig MakeScriptingConfig()
{
    eg::ScriptRuntimeConfig config;
    wchar_t buffer[MAX_PATH * 4]{};
    const DWORD length = GetModuleFileNameW(nullptr, buffer, static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer))
        return config;
    const std::filesystem::path directory = std::filesystem::path(buffer).parent_path();
    config.scriptingDirectory = directory / "scripting";
    config.libraryDirectory = config.scriptingDirectory;
    std::error_code ignored;
    if (std::filesystem::exists(directory / "python" / "Lib", ignored))
        config.pythonHome = directory / "python";
    return config;
}

constexpr int kIconResourceId = 101;
eg::render::DiligentRenderer* g_renderer = nullptr;
eg::editor::EditorPanels* g_editor = nullptr;
bool g_cursorCaptured = false;
bool g_windowMinimized = false;

void ApplyEditorTheme()
{
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0F;
    style.ChildRounding = 12.0F;
    style.FrameRounding = 7.0F;
    style.PopupRounding = 8.0F;
    style.ScrollbarRounding = 8.0F;
    style.GrabRounding = 6.0F;
    style.WindowBorderSize = 0.0F;
    style.ChildBorderSize = 2.0F;
    style.FrameBorderSize = 0.0F;
    style.WindowPadding = ImVec2(9.0F, 8.0F);
    style.FramePadding = ImVec2(9.0F, 6.0F);
    style.ItemSpacing = ImVec2(7.0F, 6.0F);
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.018F, 0.045F, 0.085F, 1.0F);
    style.Colors[ImGuiCol_ChildBg] = ImVec4(0.025F, 0.075F, 0.135F, 1.0F);
    style.Colors[ImGuiCol_PopupBg] = ImVec4(0.035F, 0.085F, 0.15F, 0.98F);
    style.Colors[ImGuiCol_Border] = ImVec4(0.02F, 0.43F, 0.88F, 0.95F);
    style.Colors[ImGuiCol_FrameBg] = ImVec4(0.055F, 0.14F, 0.24F, 1.0F);
    style.Colors[ImGuiCol_FrameBgHovered] = ImVec4(0.07F, 0.28F, 0.48F, 1.0F);
    style.Colors[ImGuiCol_FrameBgActive] = ImVec4(0.02F, 0.38F, 0.68F, 1.0F);
    style.Colors[ImGuiCol_TitleBg] = ImVec4(0.018F, 0.045F, 0.085F, 1.0F);
    style.Colors[ImGuiCol_TitleBgActive] = ImVec4(0.025F, 0.09F, 0.17F, 1.0F);
    style.Colors[ImGuiCol_Button] = ImVec4(0.035F, 0.24F, 0.42F, 1.0F);
    style.Colors[ImGuiCol_ButtonHovered] = ImVec4(0.02F, 0.48F, 0.82F, 1.0F);
    style.Colors[ImGuiCol_ButtonActive] = ImVec4(0.0F, 0.34F, 0.64F, 1.0F);
    style.Colors[ImGuiCol_Header] = ImVec4(0.025F, 0.26F, 0.46F, 0.8F);
    style.Colors[ImGuiCol_HeaderHovered] = ImVec4(0.02F, 0.43F, 0.72F, 0.9F);
    style.Colors[ImGuiCol_HeaderActive] = ImVec4(0.02F, 0.36F, 0.64F, 1.0F);
    style.Colors[ImGuiCol_CheckMark] = ImVec4(0.10F, 0.68F, 1.0F, 1.0F);
    style.Colors[ImGuiCol_SliderGrab] = ImVec4(0.05F, 0.52F, 0.9F, 1.0F);
    style.Colors[ImGuiCol_SliderGrabActive] = ImVec4(0.2F, 0.72F, 1.0F, 1.0F);
    style.Colors[ImGuiCol_Separator] = ImVec4(0.08F, 0.27F, 0.43F, 0.8F);
    style.Colors[ImGuiCol_SeparatorHovered] = ImVec4(0.04F, 0.54F, 0.88F, 1.0F);
    style.Colors[ImGuiCol_ResizeGrip] = ImVec4(0.04F, 0.43F, 0.76F, 0.4F);
    style.Colors[ImGuiCol_ResizeGripHovered] = ImVec4(0.04F, 0.58F, 0.95F, 0.8F);
    style.Colors[ImGuiCol_ResizeGripActive] = ImVec4(0.1F, 0.68F, 1.0F, 1.0F);
    style.Colors[ImGuiCol_Text] = ImVec4(0.9F, 0.95F, 1.0F, 1.0F);
    style.Colors[ImGuiCol_TextDisabled] = ImVec4(0.48F, 0.61F, 0.72F, 1.0F);
}

bool TrySelectRendererBackend(const wchar_t* commandLine,
                             eg::render::DiligentBackend& backend)
{
    if (commandLine != nullptr && std::wcsstr(commandLine, L"--renderer=d3d11") != nullptr) {
        backend = eg::render::DiligentBackend::Direct3D11;
        return true;
    }
    if (commandLine != nullptr && std::wcsstr(commandLine, L"--renderer=d3d12") != nullptr) {
        backend = eg::render::DiligentBackend::Direct3D12;
        return true;
    }

    constexpr DWORD kBackendBufferCapacity = 32;
    wchar_t configuredBackend[kBackendBufferCapacity]{};
    const DWORD length = GetEnvironmentVariableW(L"EG_ENGINE_RENDERER_BACKEND",
                                                  configuredBackend,
                                                  kBackendBufferCapacity);
    if (length == 0 || length >= kBackendBufferCapacity)
        return false;
    if (_wcsicmp(configuredBackend, L"D3D11") == 0) {
        backend = eg::render::DiligentBackend::Direct3D11;
        return true;
    }
    if (_wcsicmp(configuredBackend, L"D3D12") == 0) {
        backend = eg::render::DiligentBackend::Direct3D12;
        return true;
    }
    return false;
}

struct BackendPickerState {
    eg::render::DiligentBackend backend = eg::render::DiligentBackend::Direct3D11;
    bool accepted = false;
    bool done = false;
};

constexpr int kChooseD3D11 = 1001;
constexpr int kChooseD3D12 = 1002;

LRESULT CALLBACK BackendPickerProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    auto* state = reinterpret_cast<BackendPickerState*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        state = static_cast<BackendPickerState*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    }

    switch (message) {
    case WM_CREATE: {
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        HWND label = CreateWindowExW(0, L"STATIC",
            L"Choose the graphics backend for this editor session:",
            WS_CHILD | WS_VISIBLE, 24, 22, 390, 28, window, nullptr, instance, nullptr);
        HWND d3d11 = CreateWindowExW(0, L"BUTTON", L"Direct3D 11 (Recommended)",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON,
            24, 76, 185, 42, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kChooseD3D11)), instance, nullptr);
        HWND d3d12 = CreateWindowExW(0, L"BUTTON", L"Direct3D 12",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP,
            224, 76, 185, 42, window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kChooseD3D12)), instance, nullptr);
        const HFONT font = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        SendMessageW(label, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        SendMessageW(d3d11, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        SendMessageW(d3d12, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        SetFocus(d3d11);
        return 0;
    }
    case WM_COMMAND:
        if (state != nullptr && (LOWORD(wParam) == kChooseD3D11 || LOWORD(wParam) == kChooseD3D12)) {
            state->backend = LOWORD(wParam) == kChooseD3D12
                ? eg::render::DiligentBackend::Direct3D12
                : eg::render::DiligentBackend::Direct3D11;
            state->accepted = true;
            state->done = true;
            DestroyWindow(window);
            return 0;
        }
        break;
    case WM_CLOSE:
        if (state != nullptr) state->done = true;
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        if (state != nullptr) state->done = true;
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool ChooseRendererBackend(const wchar_t* commandLine,
                           eg::render::DiligentBackend& backend)
{
    if (TrySelectRendererBackend(commandLine, backend))
        return true;

    const HINSTANCE instance = GetModuleHandleW(nullptr);
    const wchar_t className[] = L"EGEngineBackendPickerWindow";
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.lpfnWndProc = BackendPickerProcedure;
    windowClass.hInstance = instance;
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.hbrBackground = reinterpret_cast<HBRUSH>(static_cast<INT_PTR>(COLOR_BTNFACE + 1));
    windowClass.lpszClassName = className;
    if (RegisterClassExW(&windowClass) == 0)
        return false;

    BackendPickerState state{};
    constexpr int width = 440;
    constexpr int height = 170;
    const int x = (GetSystemMetrics(SM_CXSCREEN) - width) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - height) / 2;
    HWND picker = CreateWindowExW(WS_EX_DLGMODALFRAME, className,
        L"EG Engine - Choose Renderer", WS_CAPTION | WS_SYSMENU,
        x, y, width, height, nullptr, nullptr, instance, &state);
    if (picker != nullptr) {
        ShowWindow(picker, SW_SHOW);
        UpdateWindow(picker);
        MSG message{};
        while (!state.done && GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    UnregisterClassW(className, instance);
    if (!state.accepted)
        return false;
    backend = state.backend;
    return true;
}

LRESULT WINAPI WindowProcedure(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_INPUT && g_editor != nullptr) {
        UINT size = 0;
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size,
                            sizeof(RAWINPUTHEADER)) == 0 && size > 0) {
            alignas(RAWINPUT) BYTE buffer[sizeof(RAWINPUT) + sizeof(RAWMOUSE)]{};
            if (size <= sizeof(buffer) &&
                GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buffer, &size,
                                sizeof(RAWINPUTHEADER)) == size) {
                const auto* raw = reinterpret_cast<const RAWINPUT*>(buffer);
                if (raw->header.dwType == RIM_TYPEMOUSE && g_cursorCaptured)
                    g_editor->AddRawMouseDelta(static_cast<float>(raw->data.mouse.lLastX),
                                               static_cast<float>(raw->data.mouse.lLastY));
            }
        }
        return DefWindowProcW(window, message, wParam, lParam);
    }

    if (g_renderer != nullptr) {
        std::intptr_t result = 0;
        if (g_renderer->HandleWindowMessage(window, message, wParam, lParam, result))
            return static_cast<LRESULT>(result);
    }

    switch (message) {
    case WM_KILLFOCUS:
        if (g_cursorCaptured) {
            g_cursorCaptured = false;
            ClipCursor(nullptr);
            while (ShowCursor(TRUE) < 0) {}
        }
        break;
    case WM_SIZE: {
        g_windowMinimized = wParam == SIZE_MINIMIZED;
        if (g_renderer != nullptr && !g_windowMinimized) {
            const UINT width = static_cast<UINT>(LOWORD(lParam));
            const UINT height = static_cast<UINT>(HIWORD(lParam));
            if (width > 0 && height > 0)
                g_renderer->Resize(width, height);
        }
        return 0;
    }
    case WM_DPICHANGED: {
        const auto* suggested = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        const UINT dpi = HIWORD(wParam);
        if (ImGui::GetCurrentContext() != nullptr)
            ImGui::GetIO().FontGlobalScale = static_cast<float>(dpi) / 96.0F;
        return 0;
    }
    case WM_DISPLAYCHANGE:
        if (g_renderer != nullptr) {
            RECT client{};
            if (GetClientRect(window, &client) && client.right > client.left &&
                client.bottom > client.top)
                g_renderer->Resize(static_cast<UINT>(client.right),
                                   static_cast<UINT>(client.bottom));
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0U) == SC_KEYMENU)
            return 0;
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void UpdateMouseCapture(HWND window, bool captureMouse)
{
    if (captureMouse == g_cursorCaptured)
        return;
    g_cursorCaptured = captureMouse;
    if (captureMouse) {
        RECT client{};
        GetClientRect(window, &client);
        POINT topLeft{client.left, client.top};
        POINT bottomRight{client.right, client.bottom};
        ClientToScreen(window, &topLeft);
        ClientToScreen(window, &bottomRight);
        const RECT clip{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
        ClipCursor(&clip);
        while (ShowCursor(FALSE) >= 0) {}
    } else {
        ClipCursor(nullptr);
        while (ShowCursor(TRUE) < 0) {}
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int showCommand)
{
    eg::editor::WriteStartupLog(L"Starting EG Engine.");
    const HRESULT comResult = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(comResult)) {
        eg::editor::WriteStartupLog(L"Could not initialize the COM apartment required by file dialogs.");
        MessageBoxW(nullptr, L"Windows could not initialize file-dialog services.",
                    L"EG Engine", MB_ICONERROR | MB_OK);
        return 1;
    }
    struct ComApartmentGuard {
        ~ComApartmentGuard() { CoUninitialize(); }
    };
    [[maybe_unused]] const ComApartmentGuard comApartmentGuard{};
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    eg::render::DiligentBackend selectedBackend = eg::render::DiligentBackend::Direct3D11;
    eg::editor::WriteStartupLog(L"Opening the renderer picker.");
    if (!ChooseRendererBackend(commandLine, selectedBackend)) {
        eg::editor::WriteStartupLog(L"Renderer selection was cancelled or the picker could not open.");
        return 0;
    }
    eg::editor::WriteStartupLog(selectedBackend == eg::render::DiligentBackend::Direct3D11
        ? L"Selected Diligent Direct3D 11."
        : L"Selected Diligent Direct3D 12.");

    const wchar_t* className = L"EGEngineEditorWindow";
    WNDCLASSEXW windowClass{};
    windowClass.cbSize = sizeof(windowClass);
    windowClass.style = CS_CLASSDC;
    windowClass.lpfnWndProc = WindowProcedure;
    windowClass.hInstance = instance;
    windowClass.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(kIconResourceId));
    windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    windowClass.lpszClassName = className;
    windowClass.hIconSm = windowClass.hIcon;
    if (RegisterClassExW(&windowClass) == 0) {
        eg::editor::WriteStartupLog(L"Windows could not register the editor window class.");
        return 1;
    }

    RECT windowRect{0, 0, 1440, 900};
    AdjustWindowRect(&windowRect, WS_OVERLAPPEDWINDOW, FALSE);
    HWND window = CreateWindowExW(
        0, className, L"EG Engine", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
        windowRect.right - windowRect.left, windowRect.bottom - windowRect.top,
        nullptr, nullptr, instance, nullptr);
    if (window == nullptr) {
        eg::editor::WriteStartupLog(L"Windows could not create the editor window.");
        UnregisterClassW(className, instance);
        return 1;
    }
    eg::editor::WriteStartupLog(L"Editor window created.");

    RECT client{};
    GetClientRect(window, &client);
    eg::render::DiligentRenderer renderer(selectedBackend);
    g_renderer = &renderer;
    eg::editor::WriteStartupLog(L"Initializing the Diligent renderer.");
    if (!renderer.Initialize(window, static_cast<std::uint32_t>(client.right - client.left),
                             static_cast<std::uint32_t>(client.bottom - client.top))) {
        eg::editor::WriteStartupLog(renderer.InitializationError());
        MessageBoxW(window, renderer.InitializationError(),
                    L"EG Engine", MB_ICONERROR);
        g_renderer = nullptr;
        renderer.Shutdown();
        DestroyWindow(window);
        UnregisterClassW(className, instance);
        return 1;
    }
    OutputDebugStringA(renderer.ActiveBackend());
    OutputDebugStringA(" initialized successfully.\n");
    eg::editor::WriteStartupLog(L"Diligent renderer initialized successfully; starting the editor loop.");

    ApplyEditorTheme();
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    RAWINPUTDEVICE rawMouse{};
    rawMouse.usUsagePage = 0x01;
    rawMouse.usUsage = 0x02;
    rawMouse.dwFlags = 0;
    rawMouse.hwndTarget = window;
    RegisterRawInputDevices(&rawMouse, 1, sizeof(rawMouse));

    ShowWindow(window, showCommand);
    UpdateWindow(window);

    eg::Scene scene;
    eg::editor::EditorPanels editor;
    editor.SetScriptingConfig(MakeScriptingConfig());
    eg::editor::SceneViewportRenderer viewport;
    g_editor = &editor;
    MSG message{};
    bool running = true;
    while (running) {
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!running)
            break;
        if (g_windowMinimized) {
            WaitMessage();
            continue;
        }

        // File dialogs are modal; run queued actions between completed ImGui frames.
        editor.ProcessPendingActions(reinterpret_cast<std::uintptr_t>(window), scene);
        renderer.BeginFrame();
        renderer.BeginUiFrame();
        editor.Draw(scene, viewport, renderer);
        UpdateMouseCapture(window, editor.IsCameraCapturingMouse());
        renderer.EndFrame();
    }

    g_editor = nullptr;
    g_renderer = nullptr;
    if (g_cursorCaptured) {
        ClipCursor(nullptr);
        while (ShowCursor(TRUE) < 0) {}
        g_cursorCaptured = false;
    }
    renderer.Shutdown();
    DestroyWindow(window);
    UnregisterClassW(className, instance);
    return 0;
}
