#include "diagnostics.h"
#include "result_preview.h"
#include "cluster.h"
#include "dsh.h"
#include "legacy.h"
#include "mcp.h"
#include "team.h"
#include "dsh.h"
#include "resource.h"
#include <native_ui/button.h>
#include <native_ui/combo_box.h>
#include <native_ui/check_box.h>
#include <native_ui/content_dialog.h>
#include <native_ui/expander.h>
#include <native_ui/image.h>
#include <native_ui/info_bar.h>
#include <native_ui/navigation_view.h>
#include <native_ui/pivot.h>
#include <native_ui/renderer.h>
#include <native_ui/scroll_bar.h>
#include <native_ui/segmented.h>
#include <native_ui/settings_card.h>
#include <native_ui/settings_expander.h>
#include <native_ui/text_block.h>
#include <native_ui/text_box.h>
#include <native_ui/theme_resources.h>
#include <native_ui/title_bar.h>
#include <native_ui/toggle_switch.h>
#include <dwmapi.h>
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shellscalingapi.h>
#include <winreg.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <fstream>
#include <functional>
#include <iomanip>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace {
using namespace native_ui;
using fatfish::Cluster;
using fatfish::Json;
using fatfish::narrow;
using fatfish::widen;
constexpr UINT finished = WM_APP + 1;
constexpr UINT usage_finished = WM_APP + 2;
constexpr UINT sessions_finished = WM_APP + 3;
constexpr UINT detail_finished = WM_APP + 4;
constexpr UINT tray_notification = WM_APP + 5;
constexpr UINT dialog_action = WM_APP + 6;
constexpr UINT tray_icon_id = 1;
constexpr UINT_PTR usage_timer = 1;
constexpr UINT_PTR sessions_timer = 2;
constexpr UINT_PTR notice_timer = 3;
constexpr UINT sessions_interval_ms = 5000;
constexpr int minimum_width=740, minimum_height=520;
constexpr float row_height=34;
constexpr float pool_row_height=52;
enum class List { running, pending, processed, enabled_pools, all_pools, settings, teams };
constexpr std::array lists{List::running,List::pending,List::processed,List::enabled_pools,List::all_pools,List::settings,List::teams};
struct ListViewport {
    std::string key;
    Rect bounds{};
    double offset=0, maximum=0;
};
std::shared_ptr<ImageSource> embedded_logo() {
    const auto module=GetModuleHandleW(nullptr);
    const auto resource=FindResourceW(module,MAKEINTRESOURCEW(IDR_FATFISHBOX_LOGO),RT_RCDATA);
    if (!resource) return {};
    const auto loaded=LoadResource(module,resource);
    const auto* bytes=static_cast<const std::uint8_t*>(loaded?LockResource(loaded):nullptr);
    if (!bytes) return {};
    return ImageSource::decode({bytes,SizeofResource(module,resource)});
}
std::wstring title(const Json& object, const char* member) {
    return widen(object.value(member, ""));
}
std::wstring status(const Json& row) {
    if (row.value("handoffClaimed",false)) return L"已领取";
    const auto review=row.value("reviewState","");
    if (review=="passed") return L"初步核验通过";
    if (review=="needs_repair") return L"审查未通过";
    if (review=="blocked") return L"审查受阻";
    if (review=="reviewing") return L"对抗审查中";
    if (review=="overdue") return L"审查耗时过长";
    if (review=="scheduling" || (review=="pending" && !row.value("resultVersion","").empty())) return L"等待对抗审查";
    if (row.value("status","")=="unknown" && row.value("dispatchState","")=="unconfirmed")
        return row.contains("dispatchRetryAt")?L"派发重试中":L"派发未确认";
    if (row.value("resultVersion","")=="dispatch:failed") return L"派发失败";
    static const std::map<std::string,std::wstring> labels{
        {"starting",L"启动中"},{"queued",L"待同步"},{"running",L"运行中"},{"waiting_input",L"等待输入"},
        {"cancelling_policy_violation",L"正在停止"},
        {"succeeded",L"完成"},{"cancelled",L"取消"},{"failed",L"失败"},{"unknown",L"待同步"},{"interrupted",L"中断"}};
    auto found = labels.find(row.value("status",""));
    return found == labels.end() ? L"—" : found->second;
}
ColorToken status_color(const Json& row) {
    const auto state=row.value("status","");
    const auto review=row.value("reviewState","");
    if (row.value("stale",false)) return ColorToken::status_warning;
    if (row.value("handoffClaimed",false)) return ColorToken::accent_primary;
    if (review=="needs_repair") return ColorToken::status_error;
    if (review=="blocked" || review=="overdue") return ColorToken::status_warning;
    if (review=="reviewing" || review=="scheduling") return ColorToken::accent_primary;
    if (state=="succeeded") return ColorToken::status_success;
    if (state=="failed" || state=="interrupted") return ColorToken::status_error;
    if (state=="waiting_input" || state=="unknown") return ColorToken::status_warning;
    if (state=="running") return ColorToken::accent_primary;
    return ColorToken::text_secondary;
}
std::wstring local_stamp(std::int64_t milliseconds,const wchar_t* format=L"%m-%d %H:%M") {
    if (milliseconds <= 0) return L"—";
    const auto seconds=static_cast<std::time_t>(milliseconds/1000);
    std::tm local{};
    wchar_t result[18]{};
    if (localtime_s(&local,&seconds)!=0 || !std::wcsftime(result,std::size(result),format,&local)) return L"—";
    return result;
}
std::shared_ptr<const ThemeResources> desktop_theme() {
    auto theme=std::make_shared<ThemeResources>();
    theme->set_accent(Theme::dark,0xffaba9fc);
    theme->set_accent(Theme::light,0xff5b57d1);
    for (const auto& [token,color]:std::initializer_list<std::pair<ColorToken,ArgbColor>>{
        {ColorToken::app_background,0xff13151d},{ColorToken::app_surface,0xff191c27},
        {ColorToken::app_card,0xff1b1e29},{ColorToken::app_edge,0xff2d3141},
        {ColorToken::surface_card,0xff1b1e29},{ColorToken::surface_card_edge,0xff2d3141},
        {ColorToken::chrome_caption_background,0xff171923},{ColorToken::control_fill_default,0xff262a39},
        {ColorToken::control_fill_hover,0xff34394b},{ColorToken::text_secondary,0xffb9bfd1},
        {ColorToken::text_tertiary,0xff929ab2}})
        theme->set_color(Theme::dark,token,color);
    // The light scheme keeps the same quiet surface hierarchy as the dark one so
    // switching modes never changes the page geometry.
    for (const auto& [token,color]:std::initializer_list<std::pair<ColorToken,ArgbColor>>{
        {ColorToken::app_background,0xfff3f4f8},{ColorToken::app_surface,0xfff8f9fd},
        {ColorToken::app_card,0xffffffff},{ColorToken::app_edge,0xffdfe2ec},
        {ColorToken::surface_card,0xffffffff},{ColorToken::surface_card_edge,0xffe1e4ee},
        {ColorToken::chrome_caption_background,0xfff6f7fb},{ColorToken::control_fill_default,0xffffffff},
        {ColorToken::control_fill_hover,0xffedeff6},{ColorToken::text_secondary,0xff565c6d},
        {ColorToken::text_tertiary,0xff767d90}})
        theme->set_color(Theme::light,token,color);
    return theme;
}

// Persisted appearance: one color-scheme preference and one window material.
struct Appearance {
    std::string theme="system";
    std::string backdrop="mica";
};
Theme resolve_theme(std::string_view mode) {
    if (mode=="light") return Theme::light;
    if (mode=="dark") return Theme::dark;
    DWORD light=1,size=sizeof(light),type{};
    if (RegGetValueW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",RRF_RT_REG_DWORD,&type,&light,&size)!=ERROR_SUCCESS) return Theme::dark;
    return light==0?Theme::dark:Theme::light;
}
bool system_backdrop_supported() {
    BOOL composition=FALSE;
    if (FAILED(DwmIsCompositionEnabled(&composition)) || !composition) return false;
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize=sizeof(info);
    using VersionQuery=LONG(WINAPI*)(OSVERSIONINFOW*);
    if (const auto ntdll=GetModuleHandleW(L"ntdll.dll"))
        if (const auto query=reinterpret_cast<VersionQuery>(GetProcAddress(ntdll,"RtlGetVersion"))) query(&info);
    if (info.dwMajorVersion>10) return true;
    return info.dwMajorVersion==10 && info.dwBuildNumber>=22621;
}
// DWMSBT_* values behind DWMWA_SYSTEMBACKDROP_TYPE.
int system_backdrop_type(std::string_view material) {
    if (material=="mica") return 2;
    if (material=="mica_alt") return 4;
    if (material=="acrylic") return 3;
    return 1;
}

RECT startup_bounds() {
    POINT point{};
    GetCursorPos(&point);
    const auto monitor=MonitorFromPoint(point,MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{sizeof(info)};
    if (!GetMonitorInfoW(monitor,&info)) return {CW_USEDEFAULT,CW_USEDEFAULT,1160,760};
    auto work=info.rcWork;
    UINT dpi_x=96,dpi_y=96;
    if (FAILED(GetDpiForMonitor(monitor,MDT_EFFECTIVE_DPI,&dpi_x,&dpi_y))) dpi_x=dpi_y=96;
    const auto width=work.right-work.left, height=work.bottom-work.top;
    const auto fit=[](LONG available,int desired,int minimum,UINT dpi,int percent) {
        return std::min<LONG>(available,std::max<LONG>(MulDiv(minimum,dpi,96),
            std::min<LONG>(MulDiv(desired,dpi,96),MulDiv(available,percent,100))));
    };
    const auto w=fit(width,1240,minimum_width,dpi_x,88), h=fit(height,850,minimum_height,dpi_y,91);
    work.left+=(width-w)/2;work.top+=(height-h)/2;
    work.right=work.left+w;work.bottom=work.top+h;
    return work;
}
std::wstring fixed3(double value) {
    std::wostringstream text;
    text<<std::fixed<<std::setprecision(3)<<value;
    return text.str();
}
std::wstring compact_tokens(double value) {
    constexpr std::array<std::pair<double,const wchar_t*>,3> scales{{{1e9,L"B"},{1e6,L"M"},{1e3,L"K"}}};
    for (const auto& [size,suffix]: scales)
        if (value>=size*.9999995) return fixed3(value/size)+suffix;
    return fixed3(value);
}

class App {
public:
    HWND window{};
    ~App() {
        usage_worker_.request_stop();
        sessions_worker_.request_stop();
        detail_worker_.request_stop();
        if (usage_worker_.joinable()) usage_worker_.join();
        if (sessions_worker_.joinable()) sessions_worker_.join();
        if (detail_worker_.joinable()) detail_worker_.join();
        if (worker_.joinable()) worker_.join();
    }
    void initialize_view() {
        theme_resources_=desktop_theme();
        theme_=resolve_theme(appearance_.theme);
        model_.theme=theme_;
        model_.theme_resources=theme_resources_;
        logo_ = embedded_logo();
        completed_tabs_.set_items({{"pending",L"待处理"},{"processed",L"已确认"}});
        dialog_.set_closed_handler([this](DialogResult result) {
            auto handler=std::move(dialog_result_);
            dialog_result_=nullptr;
            close_prompt_open_=false;
            if (handler) {
                pending_action_=[handler=std::move(handler),result] {handler(result);};
                PostMessageW(window,dialog_action,0,0);
            }
            InvalidateRect(window,nullptr,FALSE);
        });
    }
    // Called before the window exists: the appearance decides whether the window
    // is created with the transparent composition surface the system materials need.
    void prepare(const Json& appearance) {
        if (const auto theme=appearance.find("theme"); theme!=appearance.end() && theme->is_string())
            appearance_.theme=theme->get<std::string>();
        if (const auto backdrop=appearance.find("backdrop"); backdrop!=appearance.end() && backdrop->is_string())
            appearance_.backdrop=backdrop->get<std::string>();
        backdrop_capable_=system_backdrop_supported();
        theme_=resolve_theme(appearance_.theme);
    }
    bool uses_transparent_surface() const { return backdrop_capable_; }
    void init() {
        initialize_view();
        renderer_.initialize();
        if (backdrop_capable_) renderer_.enable_transparent_backdrop();
        renderer_.set_dpi(GetDpiForWindow(window));
        apply_appearance();
        try {cluster_.migrate_repair_queue();}
        catch (const std::exception& error) { fatfish::diagnostics::caught();notice_=widen(error.what());}
        try {
            close_behavior_=cluster_.invoke("cluster_desktop_close_behavior").at("closeBehavior").get<std::string>();
            expanded_settings_=cluster_.invoke("cluster_desktop_settings_expanders");
        } catch (const std::exception& error) { fatfish::diagnostics::caught(); notice_=widen(error.what()); }
        fields_["closeBehavior"]=widen(close_behavior_);
        taskbar_created_=RegisterWindowMessageW(L"TaskbarCreated");
        add_tray_icon();
        try { http_=std::make_unique<fatfish::McpHttpServer>(cluster_); }
        catch (const std::exception& error) { fatfish::diagnostics::caught(); http_error_=widen(error.what()); }
        redraw();
        sync_usage();
        reload();
        try {
            const auto intro=cluster_.invoke("cluster_desktop_onboarding");
            if (!intro.value("completed",false) && !intro.value("dismissed",false) &&
                settings_.value("authPath","").empty() && settings_.value("configPath","").empty()) {load_connection();page_="onboarding";redraw();}
        } catch (const std::exception&) {fatfish::diagnostics::caught();}
        SetTimer(window,usage_timer,60000,nullptr);
        sessions_timer_ready_=SetTimer(window,sessions_timer,sessions_interval_ms,nullptr)!=0;
        refresh_sessions_automatically();
    }
    void render_offscreen(std::string_view page, const fatfish::fs::path& output, UINT width, UINT height, UINT dpi,
                          std::string_view theme={}) {
        if (theme=="light") appearance_.theme="light";
        else if (theme=="dark") appearance_.theme="dark";
        initialize_view();
        if (FAILED(renderer_.initialize())) throw std::runtime_error("离屏渲染器初始化失败");
        renderer_.set_dpi(dpi);
        page_=page=="settings"?"connection":page;
        if (page.starts_with("onboarding")) {page_="onboarding";wizard_step_=page=="onboarding-models"?1:page=="onboarding-queue"?2:page=="onboarding-start"?3:0;}
        expanded_settings_={{"general",true},{"dsh",true}};
        close_behavior_=cluster_.invoke("cluster_desktop_close_behavior").at("closeBehavior").get<std::string>();
        fields_["closeBehavior"]=widen(close_behavior_);
        try {expanded_settings_=cluster_.invoke("cluster_desktop_settings_expanders");}
        catch (const std::exception&) {fatfish::diagnostics::caught();}
        // Preview the same capability decision the live window uses.
        backdrop_capable_=system_backdrop_supported();
        local_snapshot();
        if (!notice_.empty()) throw std::runtime_error(narrow(notice_));
        http_error_=L"离屏预览";
        if (page_=="connection" || page_=="onboarding") load_connection();
        const DpiScale scale(dpi);
        build_view(float(scale.dips(width)),float(scale.dips(height)),false);
        std::vector<unsigned char> png;
        if (FAILED(renderer_.capture_offscreen(width,height,dpi,model_,layout_,theme_,png)))
            throw std::runtime_error("离屏渲染失败");
        std::ofstream file(output,std::ios::binary);
        file.write(reinterpret_cast<const char*>(png.data()),static_cast<std::streamsize>(png.size()));
        file.close();
        if (!file) throw std::runtime_error("无法写入离屏 PNG");
    }
    // Applies the persisted appearance to the live window: color scheme, DWM
    // material and the surface alpha contract of the composition chain.
    void apply_appearance() {
        theme_=resolve_theme(appearance_.theme);
        backdrop_active_=backdrop_capable_ && appearance_.backdrop!="opaque";
        if (window) {
            const BOOL dark=theme_==Theme::dark;
            DwmSetWindowAttribute(window,20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/,&dark,sizeof(dark));
            const int corner=2 /*DWMWCP_ROUND*/;
            DwmSetWindowAttribute(window,33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/,&corner,sizeof(corner));
            if (backdrop_capable_) {
                const int type=system_backdrop_type(appearance_.backdrop);
                DwmSetWindowAttribute(window,38 /*DWMWA_SYSTEMBACKDROP_TYPE*/,&type,sizeof(type));
                // The window already owns the whole client area: the custom
                // caption removes the non-client frame, so the system backdrop
                // only needs the transparent composition surface. Extending the
                // frame into the client would make DWM paint its own caption and
                // caption buttons on top of the custom title bar.
                const MARGINS margins{0,0,0,0};
                DwmExtendFrameIntoClientArea(window,&margins);
            }
        }
        renderer_.set_backdrop_active(backdrop_active_);
        model_.theme=theme_;
        model_.theme_resources=theme_resources_;
        if (window) redraw();
    }
    // WM_SETTINGCHANGE: the system scheme, transparency preference or contrast
    // theme may have changed while the window is open.
    void settings_changed() {
        const auto previous=theme_;
        theme_=resolve_theme(appearance_.theme);
        if (theme_!=previous || page_=="connection") redraw();
    }
    void size(int width, int height) {
        if (!width || !height) return;
        renderer_.resize(static_cast<UINT>(width), static_cast<UINT>(height));
        redraw();
    }
    void dpi(UINT value) { renderer_.set_dpi(value); redraw(); }
    void paint() { renderer_.paint(window, model_, layout_, theme_); }
    void closing() {
        if (close_prompt_open_) return;
        commit_concurrency();
        if (close_behavior_=="tray") { minimize_to_tray(); return; }
        if (close_behavior_=="exit") { DestroyWindow(window); return; }
        close_prompt_open_=true;
        ask(L"关闭窗口时怎么处理？",
            L"进入托盘后，肥鱼重工和本机 MCP 服务会继续运行。可以在「设置 → 常规」里记住默认行为。",
            L"进入托盘",[this] {minimize_to_tray();},
            L"直接退出",[this] {DestroyWindow(window);});
    }
    void remove_tray_icon() {
        if (!tray_registered_) return;
        auto icon=tray_icon();
        Shell_NotifyIconW(NIM_DELETE,&icon);
        tray_registered_=false;
    }
    bool taskbar_recreated(UINT message) {
        if (!taskbar_created_ || message!=taskbar_created_) return false;
        tray_registered_=false;
        add_tray_icon();
        if (in_tray_ && !tray_registered_) restore_window();
        return true;
    }
    void tray_event(WPARAM position,LPARAM event) {
        if (close_prompt_open_) return;
        const auto notification=LOWORD(event);
        if (notification==NIN_SELECT || notification==NIN_KEYSELECT || notification==WM_LBUTTONUP || notification==WM_LBUTTONDBLCLK) {
            restore_window();
        } else if (notification==WM_CONTEXTMENU || notification==WM_RBUTTONUP) {
            POINT point{GET_X_LPARAM(position),GET_Y_LPARAM(position)};
            if (notification==WM_RBUTTONUP || (point.x==-1 && point.y==-1)) GetCursorPos(&point);
            show_tray_menu(point);
        }
    }
    void activate(bool active) {
        model_.active = active;
        if (!active) {
            if (dialog_.is_open()) dialog_.deactivate(model_);
            commit_concurrency();
            ComboBox::dismiss(model_);
            refresh_combo_layout();
            TextBox::cancel_editing(model_,model_.focused);
            if (GetCapture()==window) ReleaseCapture();
        }
        InvalidateRect(window,nullptr,FALSE);
    }
    bool caption_control(POINT point) const {
        const auto* control = widget(model_,hit(point.x,point.y));
        return control && control->kind == WidgetKind::button && control->surface == "titlebar.titlebar";
    }
    bool in_caption(POINT point) const {
        return DpiScale(GetDpiForWindow(window)).dips(point.y) < model_.caption_height;
    }
    void hover(int x, int y) {
        if (drag_list_) {
            const auto id=control_id(viewport(*drag_list_).key);
            if (auto* bar=widget(model_,id); bar && scroll_bar_.pointer_move(*bar,control_bounds(id),dip_point(x,y))) {
                move_list(*drag_list_,ScrollBar::value(*bar));
            }
            return;
        }
        if (const auto* field=widget(model_,model_.pressed); field && field->kind==WidgetKind::textbox &&
            GetCapture()==window) {
            const auto point=dip_point(x,y);
            if (TextBox::pointer(model_,layout_,model_.pressed,point.x,point.y,true))
                InvalidateRect(window,nullptr,FALSE);
            return;
        }
        if (model_.hovered != hit(x,y)) {
            model_.hovered = hit(x,y);
            InvalidateRect(window, nullptr, FALSE);
        }
        TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,window,0};
        TrackMouseEvent(&track);
    }
    void leave() { model_.hovered = none; InvalidateRect(window, nullptr, FALSE); }
    void down(int x, int y,bool double_click=false) {
        auto which = hit(x,y);
        if (!model_.ui.choice.empty() && which < choice_base) {
            ComboBox::dismiss(model_);
            refresh_combo_layout();
            return;
        }
        if (which!=model_.focused) {
            commit_concurrency();
            which=hit(x,y);
        }
        auto* w = widget(model_,which);
        if (which < choice_base && !interactive(w)) return;
        SetFocus(window);
        model_.focused = which;
        model_.pressed = which;
        model_.focus_visible = true;
        if (w && ScrollBar::matches(*w)) {
            if (const auto list=list_for(w->key); list &&
                scroll_bar_.pointer_down(*w,control_bounds(which),dip_point(x,y))) {
                drag_list_=list;
                SetCapture(window);
                move_list(*list,ScrollBar::value(*w));
            }
            return;
        }
        if (w && w->kind == WidgetKind::textbox) {
            TextEditor::focus(model_.ui,w->value,which);
            const auto point=dip_point(x,y);
            if (double_click) TextBox::select_word(model_,layout_,which,point.x,point.y);
            else TextBox::pointer(model_,layout_,which,point.x,point.y,GetKeyState(VK_SHIFT)<0);
        }
        SetCapture(window);
        InvalidateRect(window,nullptr,FALSE);
    }
    void up(int x, int y) {
        if (drag_list_) {
            lost_capture();
            if (GetCapture()==window) ReleaseCapture();
            return;
        }
        const int pressed = model_.pressed;
        model_.pressed = none;
        if (GetCapture() == window) ReleaseCapture();
        if (pressed == hit(x,y)) click(pressed);
        InvalidateRect(window,nullptr,FALSE);
    }
    void lost_capture() {
        drag_list_.reset();
        scroll_bar_.pointer_up();
        model_.pressed=none;
        InvalidateRect(window,nullptr,FALSE);
    }
    void wheel(int x,int y,int delta) {
        const auto point=dip_point(x,y);
        if (!model_.ui.choice.empty()) {
            if (!WidgetLayout::contains(layout_.choices,point.x,point.y)) return;
            const float maximum=layout_.choices_extent-(layout_.choices.bottom-layout_.choices.top);
            model_.ui.choice_scroll=std::clamp(model_.ui.choice_scroll-36.f*delta/WHEEL_DELTA,0.f,std::max(0.f,maximum));
            refresh_combo_layout();
        } else {
            for (const auto list:lists) {
                const auto& view=viewport(list);
                if (WidgetLayout::contains(view.bounds,point.x,point.y)) {
                    UINT lines=3;
                    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES,0,&lines,0);
                    const double step=lines==WHEEL_PAGESCROLL?std::max(1.f,(view.bounds.bottom-view.bounds.top)/row_height-2):lines*0.5;
                    move_list(list,view.offset-step*delta/WHEEL_DELTA);
                    break;
                }
            }
            if (TextBox::wheel(model_,layout_,point.x,point.y,-0.4f*delta))
                InvalidateRect(window,nullptr,FALSE);
        }
        hover(x,y);
    }
    bool key(WPARAM pressed) {
        if (pressed == VK_TAB) {
            commit_concurrency();
            if (ComboBox::dismiss(model_)) refresh_combo_layout();
            std::vector<int> controls;
            for (std::size_t i = 0; i < model_.ui.widgets.size(); ++i) {
                const auto& w = model_.ui.widgets[i];
                if (interactive(&w) && (w.kind!=WidgetKind::tab || w.tab_stop))
                    controls.push_back(widget_base + int(i));
            }
            if (controls.empty()) return true;
            auto current = std::find(controls.begin(),controls.end(),model_.focused);
            const int n = int(controls.size());
            const int step = (GetKeyState(VK_SHIFT) < 0) ? -1 : 1;
            int index = current == controls.end() ? (step > 0 ? 0 : n - 1) : (int(current-controls.begin()) + n + step) % n;
            model_.focused = controls[index];
            model_.focus_visible = true;
            if (const auto* control=widget(model_,model_.focused); control && control->surface.starts_with("settings.")) {
                const auto& view=viewport(List::settings);
                const auto bounds=control_bounds(model_.focused);
                if (bounds.top<view.bounds.top)
                    move_list(List::settings,view.offset+(bounds.top-view.bounds.top)/row_height);
                else if (bounds.bottom>view.bounds.bottom)
                    move_list(List::settings,view.offset+(bounds.bottom-view.bounds.bottom)/row_height);
            }
            if (auto* box = widget(model_,model_.focused); box && box->kind == WidgetKind::textbox)
                TextEditor::focus(model_.ui,box->value,model_.focused);
            InvalidateRect(window,nullptr,FALSE);
            return true;
        }
        const bool alternate=GetKeyState(VK_MENU)<0;
        const std::map<WPARAM,std::string_view> combo_keys{{VK_UP,alternate?"Alt+Up":"Up"},
            {VK_DOWN,alternate?"Alt+Down":"Down"},{VK_HOME,"Home"},{VK_END,"End"},{VK_ESCAPE,"Escape"},
            {VK_RETURN,"Enter"},{VK_SPACE,"Space"}};
        if (auto key=combo_keys.find(pressed); key!=combo_keys.end()) {
            ComboBoxChange change;
            if (ComboBox::handle_key(model_,key->second,&change)) {
                combo_changed(change);
                return true;
            }
        }
        auto* box = widget(model_,model_.focused);
        if (!box || !box->enabled) return false;
        if (dialog_.is_open()) {
            const std::map<WPARAM,std::string_view> chords{{VK_RETURN,"Enter"},{VK_ESCAPE,"Escape"},
                {VK_TAB,"Tab"},{VK_LEFT,"Left"},{VK_RIGHT,"Right"},{VK_UP,"Up"},{VK_DOWN,"Down"}};
            if (const auto chord=chords.find(pressed); chord!=chords.end() &&
                dialog_.handle_key(model_,layout_,chord->second)) {
                redraw();
                return true;
            }
        }
        if (Segmented::is_segment(*box)) {
            const std::map<WPARAM,std::string_view> keys{{VK_LEFT,"Left"},{VK_RIGHT,"Right"},
                {VK_HOME,"Home"},{VK_END,"End"},{VK_RETURN,"Enter"},{VK_SPACE,"Space"}};
            if (const auto key=keys.find(pressed); key!=keys.end() &&
                Segmented::handle_key(model_,"pools.segment",key->second).handled) {
                redraw();
                return true;
            }
        }
        if (box->kind==WidgetKind::tab) {
            const std::map<WPARAM,std::string_view> keys{{VK_LEFT,"Left"},{VK_RIGHT,"Right"},
                {VK_HOME,"Home"},{VK_END,"End"},{VK_RETURN,"Enter"},{VK_SPACE,"Space"}};
            if (const auto key=keys.find(pressed); key!=keys.end() &&
                completed_tabs_.handle_key(model_,layout_,model_.focused,key->second)) {
                redraw();
                return true;
            }
        }
        if (SettingsCard::clickable(*box) && (pressed==VK_RETURN || pressed==VK_SPACE)) {
            click(model_.focused);
            return true;
        }
        if ((Expander::is_header(*box) || SettingsExpander::is_header(*box)) &&
            (pressed==VK_RETURN || pressed==VK_SPACE)) {
            click(model_.focused);
            return true;
        }
        if (box->visual==WidgetVisual::toggle_switch && pressed==VK_SPACE)
            return ToggleSwitch::key_down(model_,"Space");
        if (box->kind==WidgetKind::checkbox && pressed==VK_SPACE) {
            click(model_.focused);
            return true;
        }
        if (ScrollBar::matches(*box)) {
            const std::map<WPARAM,std::string_view> keys{{VK_UP,"Up"},{VK_DOWN,"Down"},
                {VK_HOME,"Home"},{VK_END,"End"},{VK_PRIOR,"PageUp"},{VK_NEXT,"PageDown"}};
            if (const auto key=keys.find(pressed); key!=keys.end() && ScrollBar::key(*box,key->second)) {
                if (const auto list=list_for(box->key)) move_list(*list,ScrollBar::value(*box));
                return true;
            }
        }
        if (box->kind == WidgetKind::button && (pressed == VK_RETURN || pressed == VK_SPACE)) {
            click(model_.focused);
            return true;
        }
        if (box->kind != WidgetKind::textbox) return false;
        if (pressed==VK_RETURN && box->binding.starts_with("schedule.concurrency.")) {
            commit_concurrency();
            return true;
        }
        const bool control=GetKeyState(VK_CONTROL)<0, extend=GetKeyState(VK_SHIFT)<0;
        if (control && pressed=='V') {
            if (box->read_only) return true;
            if (OpenClipboard(window)) {
                if (HANDLE item=GetClipboardData(CF_UNICODETEXT)) {
                    const auto count=GlobalSize(item)/sizeof(wchar_t);
                    if (const auto* text=static_cast<const wchar_t*>(GlobalLock(item))) {
                        const auto end=std::find(text,text+count,L'\0');
                        if (end!=text+count) insert({text,static_cast<std::size_t>(end-text)});
                        GlobalUnlock(item);
                    }
                }
                CloseClipboard();
            }
            return true;
        }
        if (control && (pressed=='C' || pressed=='X')) {
            const auto text=TextBox::selected_text(model_,model_.focused);
            if (!text.empty() && copy_text(text) && pressed=='X' && !box->read_only) {
                TextEditor::key(model_.ui,box->value,model_.focused,"delete");
                text_changed(*box);
            }
            return true;
        }
        if (control && pressed=='A') {
            TextBox::select_all(model_,model_.focused);
            InvalidateRect(window,nullptr,FALSE);
            return true;
        }
        const std::map<WPARAM,std::string_view> navigation{{VK_HOME,control?"Ctrl+Home":"Home"},
            {VK_END,control?"Ctrl+End":"End"},{VK_UP,"Up"},{VK_DOWN,"Down"},{VK_PRIOR,"PageUp"},{VK_NEXT,"PageDown"}};
        if (const auto found=navigation.find(pressed); found!=navigation.end() &&
            TextBox::key(model_,layout_,found->second,extend)) {
            InvalidateRect(window,nullptr,FALSE);
            return true;
        }
        const std::map<WPARAM,std::string_view> editing{{VK_LEFT,control?"word-left":"left"},
            {VK_RIGHT,control?"word-right":"right"},{VK_DELETE,control?"word-delete":"delete"},
            {VK_BACK,control?"word-backspace":"backspace"}};
        const auto found=editing.find(pressed);
        if (found==editing.end()) return false;
        if (!box->read_only || pressed==VK_LEFT || pressed==VK_RIGHT) {
            TextEditor::key(model_.ui,box->value,model_.focused,found->second,extend);
            text_changed(*box);
        }
        return true;
    }
    void type(wchar_t c) {
        if (c>=0xd800 && c<=0xdbff) { surrogate_=c;return; }
        const auto high=std::exchange(surrogate_,wchar_t{});
        if (c>=0xdc00 && c<=0xdfff) {
            if (high) {
                const wchar_t pair[]{high,c};
                insert({pair,std::size(pair)});
            }
            return;
        }
        if (c >= 32 || c == L'\r') {
            if (c == L'\r') c = L'\n';
            insert(std::wstring_view(&c,1));
        }
    }
    void key_up(WPARAM key) {
        if (key!=VK_SPACE) return;
        const auto* field=widget(model_,model_.focused);
        if (field && field->visual==WidgetVisual::toggle_switch && ToggleSwitch::key_up(model_,"Space"))
            save_schedule(field->action,field->selected);
    }
    void receive() {
        if (worker_.joinable()) worker_.join();
        busy_ = false;
        if (error_.empty()) {
            notice_.clear();
            try {
                auto completed=std::exchange(result_,std::nullopt);
                auto callback=std::move(callback_);
                if (completed && callback) callback(std::move(*completed));
            } catch (const std::exception& error) { fatfish::diagnostics::caught();
                notice_=widen(error.what());
            }
        } else {
            notice_ = error_;
            notice_severity_=InfoBarSeverity::error;
            if (page_=="pools") {
                try { settings_=cluster_.invoke("cluster_get_settings");update_pools(); }
                catch (const std::exception&) { fatfish::diagnostics::caught();}
            }
        }
        redraw();
    }
    void sync_usage() {
        if (usage_busy_) return;
        if (usage_worker_.joinable()) usage_worker_.join();
        usage_busy_=true;
        usage_worker_=std::jthread([this](std::stop_token stop) {
            try { cluster_.refresh_usage(stop); }
            catch (const std::exception&) { fatfish::diagnostics::caught();}
            if (!stop.stop_requested()) PostMessageW(window,usage_finished,0,0);
        });
    }
    void receive_usage() {
        if (usage_worker_.joinable()) usage_worker_.join();
        usage_busy_=false;
        if (page_=="sessions" && GetCapture()!=window && !sessions_worker_.joinable())
            refresh_sessions_automatically();
    }
    void refresh_sessions_automatically(bool manual=false) {
        if ((page_!="sessions" && page_!="detail") || current_queue_.empty()) return;
        if (manual) {
            sync_usage();
            refresh_requested_=sessions_worker_.joinable();
        }
        if (IsIconic(window) || sessions_worker_.joinable()) return;
        if (sessions_snapshot_) apply_session_refresh();
        sessions_generation_=snapshot_generation_;
        const auto scoped=cluster_.for_queue(current_queue_);
        sessions_worker_=std::jthread([this,scoped](std::stop_token stop) {
            try {
                sessions_snapshot_=scoped.desktop_snapshot(&desktop_monitor_,stop);
                (*sessions_snapshot_)["teamQueue"]=cluster_.invoke("team_get_queue",{{"queueId",sessions_snapshot_->at("queueId")}});
                sessions_error_.clear();
            } catch (...) { fatfish::diagnostics::caught(); sessions_error_=L"会话同步失败，详情见 logs 日志"; }
            if (!stop.stop_requested()) PostMessageW(window,sessions_finished,0,0);
        });
        if (GetCapture()!=window) redraw();
    }
    void receive_sessions() {
        if (sessions_worker_.joinable()) sessions_worker_.join();
        apply_session_refresh();
        if (std::exchange(refresh_requested_,false)) refresh_sessions_automatically();
    }
    // Runs the action an accepted dialog deferred, on the UI thread message loop.
    // Informational dialog with a single close command.
    void tell(std::wstring title,std::wstring message) {
        ContentDialogOptions options;
        options.id="dialog.tell";
        options.title=std::move(title);
        options.subtitle=std::move(message);
        options.close={"close",L"关闭",true};
        options.default_button=DialogButton::close;
        options.fit_to_content=true;
        pending_dialog_=std::move(options);
        dialog_result_=nullptr;
        redraw();
    }
    // The toast expired: clear it and repaint without it.
    void expire_notice() {
        KillTimer(window,notice_timer);
        notice_armed_.clear();
        if (notice_.empty()) return;
        notice_.clear();
        redraw();
    }
    void run_pending_action() {
        auto action=std::move(pending_action_);
        pending_action_=nullptr;
        if (action) action();
        redraw();
    }
    void receive_detail_result() {
        if (detail_worker_.joinable()) detail_worker_.join();
        auto response=std::exchange(detail_reply_,std::nullopt);
        auto error=std::exchange(detail_worker_error_,std::wstring{});
        if (detail_worker_generation_!=detail_generation_) {
            if (result_loading_) read_detail_result();
            return;
        }
        result_loading_=false;
        detail_read_error_=std::move(error);
        if (response) {
            if (response->contains("session")) selected_=std::move(response->at("session"));
            for (const auto& message:response->at("messages")) {
                if (message.value("type","")=="dispatch/error") continue;
                if (!output_.empty()) output_+=L"\r\n\r\n";
                output_+=title(message,"text");
            }
            failure_=response->value("failure",Json::object());
            detail_read_error_=title(*response,"readError");
            detail_from_history_=response->value("resultSource","")=="dsh_history";
            result_loaded_=true;
        }
        redraw();
    }
    void apply_session_refresh() {
        if (sessions_worker_.joinable() || GetCapture()==window || !model_.ui.choice.empty()) return;
        auto snapshot=std::exchange(sessions_snapshot_,std::nullopt);
        if (sessions_generation_!=snapshot_generation_) return;
        if (snapshot) {
            apply_sessions(*snapshot);
            session_sync_at_=fatfish::now();
            session_live_checked_=snapshot->at("liveChecked").get<int>();
            session_live_stale_=snapshot->at("liveStale").get<int>();
        }
        if (page_=="sessions" || page_=="detail") redraw();
    }
private:
    Cluster cluster_;
    std::unique_ptr<fatfish::McpHttpServer> http_;
    std::wstring http_error_;
    SurfaceRenderer renderer_;
    WidgetModel model_;
    WidgetLayout layout_{1,1};
    TitleBar title_bar_;
    NavigationView navigation_;
    Pivot completed_tabs_{{.header_height=34,.header_padding=24,.header_gap=12}};
    std::shared_ptr<ImageSource> logo_;
    UINT taskbar_created_=0;
    bool tray_registered_=false,in_tray_=false,restore_maximized_=false,close_prompt_open_=false;
    std::string close_behavior_="ask";
    Json expanded_settings_={{"general",true}};
    std::map<std::string,std::wstring> fields_;
    Json running_=Json::array(), pending_=Json::array(), processed_=Json::array();
    Json settings_=Json::object(), overview_=Json::object(), selected_;
    Json team_settings_=Json::object(),queue_team_=Json::object();
    bool compact_completed_=false;
    Json dsh_profiles_=Json::object(), detected_dsh_=Json::array();
    std::string active_dsh_profile_, draft_dsh_profile_;
    std::wstring detected_auth_;
    bool automatic_auth_{};
    Json queues_=Json::array();
    std::string current_queue_;
    std::map<std::string,std::vector<std::string>> account_models_;
    std::set<std::string> expanded_accounts_;
    std::vector<Json> visible_sessions_;
    std::jthread worker_;
    std::jthread usage_worker_;
    std::jthread sessions_worker_;
    std::jthread detail_worker_;
    std::optional<Json> detail_reply_;
    std::wstring detail_worker_error_,detail_read_error_;
    bool detail_from_history_=false;
    std::uint64_t detail_generation_=0,detail_worker_generation_=0;
    Json failure_=Json::object();
    std::optional<Json> sessions_snapshot_;
    fatfish::DesktopMonitor desktop_monitor_;
    std::wstring sessions_error_;
    std::uint64_t snapshot_generation_=0,sessions_generation_=0;
    std::int64_t session_sync_at_=0;
    int session_live_checked_=0,session_live_stale_=0;
    bool refresh_requested_=false,sessions_timer_ready_=false;
    bool usage_busy_=false;
    std::optional<Json> result_;
    std::function<void(Json)> callback_;
    std::wstring notice_, error_, output_, notice_armed_;
    InfoBarSeverity notice_severity_=InfoBarSeverity::informational;
    wchar_t surrogate_{};
    bool result_loaded_=false,result_loading_=false;
    Appearance appearance_;
    std::shared_ptr<const ThemeResources> theme_resources_;
    Theme theme_=Theme::dark;
    bool backdrop_capable_=false,backdrop_active_=false;
    ContentDialog dialog_;
    std::optional<ContentDialogOptions> pending_dialog_;
    std::function<void(DialogResult)> dialog_result_;
    std::function<void()> pending_action_;
    std::string page_ = "sessions";
    std::array<ListViewport,7> viewports_{{{"scroll.running"},{"scroll.pending"},{"scroll.processed"},
        {"scroll.enabled_pools"},{"scroll.all_pools"},{"scroll.settings"},{"scroll.teams"}}};
    ScrollBar scroll_bar_;
    std::optional<List> drag_list_;
    bool busy_ = false;
    bool navigation_open_ = true;
    bool enabled_models_only_=false,pools_initialized_=false,wizard_copied_=false;
    int wizard_step_=0;

    static bool interactive(const Widget* w) {
        return w && w->enabled && (w->kind==WidgetKind::textbox || w->kind==WidgetKind::button ||
            w->kind==WidgetKind::select || w->kind==WidgetKind::checkbox || w->kind==WidgetKind::tab ||
            Expander::is_header(*w) ||
            SettingsExpander::is_header(*w) || Segmented::is_segment(*w) || SettingsCard::is_card(*w) ||
            w->visual==WidgetVisual::toggle_switch || ScrollBar::matches(*w));
    }
    NOTIFYICONDATAW tray_icon() const {
        NOTIFYICONDATAW icon{};
        icon.cbSize=sizeof(icon);
        icon.hWnd=window;
        icon.uID=tray_icon_id;
        return icon;
    }
    void add_tray_icon() {
        if (tray_registered_) return;
        auto icon=tray_icon();
        icon.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP|NIF_SHOWTIP;
        icon.uCallbackMessage=tray_notification;
        icon.hIcon=LoadIconW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(IDI_FATFISHBOX));
        wcscpy_s(icon.szTip,L"肥鱼重工");
        tray_registered_=Shell_NotifyIconW(NIM_ADD,&icon)!=FALSE;
        if (tray_registered_) {
            icon.uVersion=NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION,&icon);
        }
    }
    void minimize_to_tray() {
        if (in_tray_) return;
        add_tray_icon();
        if (!tray_registered_) {
            notice_=L"托盘暂不可用，窗口已最小化到任务栏。";
            redraw();
            ShowWindow(window,SW_MINIMIZE);
            return;
        }
        WINDOWPLACEMENT placement{sizeof(placement)};
        GetWindowPlacement(window,&placement);
        restore_maximized_=IsZoomed(window) || (placement.flags&WPF_RESTORETOMAXIMIZED)!=0;
        in_tray_=true;
        ShowWindow(window,SW_HIDE);
    }
    void restore_window() {
        const auto command=in_tray_ && restore_maximized_?SW_SHOWMAXIMIZED:SW_RESTORE;
        if (in_tray_ || IsIconic(window) || !IsWindowVisible(window)) ShowWindow(window,command);
        in_tray_=false;
        SetForegroundWindow(window);
    }
    void show_tray_menu(POINT point) {
        const auto menu=CreatePopupMenu();
        if (!menu) return;
        enum Command { open=1, copy, settings, hide, exit };
        const auto ready=MF_STRING|(busy_?MF_GRAYED:MF_ENABLED);
        AppendMenuW(menu,MF_STRING,open,L"打开肥鱼重工");
        SetMenuDefaultItem(menu,open,FALSE);
        AppendMenuW(menu,MF_STRING|(current_queue_.empty()?MF_GRAYED:MF_ENABLED),copy,L"复制接入说明");
        AppendMenuW(menu,ready,settings,L"设置");
        AppendMenuW(menu,MF_STRING|(in_tray_?MF_GRAYED:MF_ENABLED),hide,L"进入托盘");
        AppendMenuW(menu,MF_SEPARATOR,0,nullptr);
        AppendMenuW(menu,MF_STRING,exit,L"退出");
        SetForegroundWindow(window);
        const auto selected=TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,point.x,point.y,0,window,nullptr);
        DestroyMenu(menu);
        PostMessageW(window,WM_NULL,0,0);
        switch (selected) {
        case open: restore_window(); break;
        case copy:
            try { copy_agent_setup(); }
            catch (const std::exception& error) { fatfish::diagnostics::caught(); restore_window(); notice_=widen(error.what()); redraw(); }
            break;
        case settings: restore_window(); nav("connection"); break;
        case hide: commit_concurrency(); minimize_to_tray(); break;
        case exit: commit_concurrency(); DestroyWindow(window); break;
        }
    }
    bool save_close_behavior(const std::string& value) {
        try {
            close_behavior_=cluster_.invoke("cluster_desktop_close_behavior",{{"closeBehavior",value}}).at("closeBehavior").get<std::string>();
            fields_["closeBehavior"]=widen(close_behavior_);
            return true;
        } catch (const std::exception& error) { fatfish::diagnostics::caught();
            notice_=L"关闭行为保存失败 · "+widen(error.what());
            redraw();
            return false;
        }
    }
    ListViewport& viewport(List list) { return viewports_.at(static_cast<std::size_t>(list)); }
    const ListViewport& viewport(List list) const { return viewports_.at(static_cast<std::size_t>(list)); }
    std::optional<List> list_for(std::string_view key) const {
        for (const auto list:lists)
            if (viewport(list).key==key) return list;
        return {};
    }
    int control_id(std::string_view key) const {
        if (key.empty()) return none;
        const auto it=std::ranges::find(model_.ui.widgets,key,&Widget::key);
        return it==model_.ui.widgets.end()?none:widget_base+static_cast<int>(it-model_.ui.widgets.begin());
    }
    Rect control_bounds(int id) const {
        const auto it=std::ranges::find(layout_.widgets,id,&WidgetPlacement::id);
        return it==layout_.widgets.end()?Rect{}:it->bounds;
    }
    Point dip_point(int x,int y) const {
        const DpiScale scale(GetDpiForWindow(window));
        return {float(scale.dips(x)),float(scale.dips(y))};
    }
    void move_list(List list,double value) {
        auto& view=viewport(list);
        const auto offset=std::clamp(value,0.0,view.maximum);
        if (view.offset==offset) {
            InvalidateRect(window,nullptr,FALSE);
            return;
        }
        if (list==List::enabled_pools) commit_concurrency();
        view.offset=offset;
        redraw();
    }
    void refresh_combo_layout() {
        rebuild_choice_layout(layout_,model_);
        InvalidateRect(window,nullptr,FALSE);
    }
    void combo_changed(const ComboBoxChange& change) {
        refresh_combo_layout();
        ComboBox::reveal_candidate(model_,layout_);
        refresh_combo_layout();
        if (!change.selection_changed) return;
        if (change.key.starts_with("schedule.")) save_schedule(change.key,change.new_value);
        else if (change.key=="appearance.theme" || change.key=="appearance.backdrop") {
            fields_[change.key]=widen(change.new_value);
            const std::string_view member=change.key=="appearance.theme"?
                std::string_view("theme"):std::string_view("backdrop");
            try {
                const auto value=cluster_.invoke("cluster_desktop_appearance",
                    {{std::string(member),change.new_value}});
                appearance_.theme=value.value("theme","system");
                appearance_.backdrop=value.value("backdrop","mica");
                apply_appearance();
                notice_=member=="theme"?L"主题已切换":L"窗口材质已切换";
            } catch (const std::exception& error) { fatfish::diagnostics::caught();
                notice_=L"外观设置保存失败 · "+widen(error.what());
            }
            redraw();
        }
        else if (change.key=="closeBehavior") {
            if (save_close_behavior(change.new_value)) notice_=L"关闭行为已保存";
            redraw();
        }
        else if (change.key=="queueId") {
            try { switch_queue(change.new_value); }
            catch (const std::exception& error) { fatfish::diagnostics::caught(); notice_=widen(error.what()); redraw(); }
        }
        else if (change.key=="dshProfile") {
            select_dsh_profile(change.new_value);
            redraw();
        }
        else fields_[change.key]=widen(change.new_value);
    }

    void insert(std::wstring_view text) {
        auto* box = widget(model_,model_.focused);
        if (!box || box->kind!=WidgetKind::textbox || !box->enabled || box->read_only) return;
        if (TextEditor::insert(model_.ui,box->value,model_.focused,text,false,
            box->text_box?box->text_box->max_length:0))
            text_changed(*box);
    }
    void text_changed(const Widget& box) {
        if (!box.read_only && !box.binding.empty()) fields_[box.binding]=box.value;
        TextBox::reveal(model_,layout_);
        InvalidateRect(window,nullptr,FALSE);
    }
    int hit(int x, int y) const {
        const DpiScale scale(GetDpiForWindow(window));
        return layout_.hit(float(scale.dips(x)),float(scale.dips(y)));
    }
    void job(std::function<Json()> work, std::function<void(Json)> after) {
        if (busy_) return;
        if (worker_.joinable()) worker_.join();
        busy_ = true;
        result_.reset();
        error_.clear();
        callback_ = std::move(after);
        notice_ = L"正在处理…";
        redraw();
        worker_ = std::jthread([this, work=std::move(work)] {
            try { result_ = work(); }
            catch (const std::exception& e) { fatfish::diagnostics::caught();
                try { error_ = widen(e.what()); } catch (...) { fatfish::diagnostics::caught(); error_ = L"操作失败"; }
            }
            catch (...) { fatfish::diagnostics::caught(); error_=L"操作失败，详情见 logs 日志"; }
            PostMessageW(window,finished,0,0);
        });
    }
    void call(std::string operation, Json input, std::function<void(Json)> after) {
        const auto scoped=current_queue_.empty()?cluster_:cluster_.for_queue(current_queue_);
        job([scoped, operation=std::move(operation), input=std::move(input)] { return scoped.invoke(operation,input); },
            std::move(after));
    }
    // Modal confirmation rendered by the ContentDialog component. The accepted
    // work runs on the next message, after the component finished closing.
    void ask(std::wstring title,std::wstring message,std::wstring primary,std::function<void()> accepted,
             std::wstring secondary={},std::function<void()> alternate={}) {
        ContentDialogOptions options;
        options.id="dialog.ask";
        options.title=std::move(title);
        options.subtitle=std::move(message);
        options.primary={"primary",std::move(primary),true};
        if (!secondary.empty()) options.secondary={"secondary",std::move(secondary),true};
        options.close={"close",L"取消",true};
        options.default_button=DialogButton::primary;
        options.fit_to_content=true;
        pending_dialog_=std::move(options);
        dialog_result_=[accepted=std::move(accepted),alternate=std::move(alternate)](DialogResult result) {
            if (result==DialogResult::primary && accepted) accepted();
            else if (result==DialogResult::secondary && alternate) alternate();
        };
        redraw();
    }
    void apply_pools(const Json& value) {
        if (value.contains("settings") && value.at("settings").is_object()) settings_=value.at("settings");
        notice_severity_=InfoBarSeverity::success;
        update_pools();
        redraw();
    }
    void set_dsh_draft(const Json& row) {
        for (auto key : {"configPath","authPath"})
            fields_[key]=title(row,key);
        fields_["dshName"]=title(row,"name");
        automatic_auth_=row.value("automaticAuth",false);
        detected_auth_=fields_.at("authPath");
        fields_["permission"]=L"danger-full-access";fields_["preset"]=L"ptc";
    }
    void select_dsh_profile(const std::string& choice) {
        fields_["dshProfile"]=widen(choice);
        draft_dsh_profile_=choice;
        if (choice=="new") {
            set_dsh_draft(Json::object());
        } else if (choice.starts_with("detected:")) {
            const auto& candidate=detected_dsh_.at(std::stoul(choice.substr(9)));
            draft_dsh_profile_="new";
            set_dsh_draft(candidate);
            for (const auto& [id,saved]:dsh_profiles_.items()) {
                const auto same=[&](const char* key) {
                    return _wcsicmp(title(saved,key).c_str(),title(candidate,key).c_str())==0;
                };
                const auto services=[](const std::wstring& path) {
                    return std::filesystem::path(path).parent_path().parent_path();
                };
                const auto old_services=services(title(saved,"authPath"));
                const auto new_services=services(title(candidate,"authPath"));
                const bool same_managed=candidate.value("automaticAuth",false) &&
                    _wcsicmp(new_services.filename().c_str(),L"services")==0 &&
                    _wcsicmp(old_services.c_str(),new_services.c_str())==0;
                if (same("configPath") && (same("authPath") || same_managed ||
                    (!fields_.at("configPath").empty() && saved.value("automaticAuth",false)))) {
                    draft_dsh_profile_=id;
                    if (saved.at("name")!="") fields_["dshName"]=title(saved,"name");

                    break;
                }
            }
        } else set_dsh_draft(dsh_profiles_.at(choice));
    }
    void load_connection(std::wstring success_notice={}) {
        auto list=cluster_.invoke("cluster_list_dsh_profiles");
        dsh_profiles_=std::move(list.at("profiles"));
        active_dsh_profile_=list.at("current").get<std::string>();
        select_dsh_profile(active_dsh_profile_);
        if (!success_notice.empty()) notice_=std::move(success_notice);
    }
    void show_dsh_detection(Json candidates,bool after_authorization=false) {
        detected_dsh_=std::move(candidates);
        const auto reachable=std::ranges::count_if(detected_dsh_,[](const Json& row){return row.at("reachable")==true;});
        const auto desktop=std::ranges::find_if(detected_dsh_,[](const Json& row){
            return row.value("desktopPlugin",false) && row.value("reachable",false);
        });
        if (after_authorization && desktop!=detected_dsh_.end()) {
            select_dsh_profile("detected:"+std::to_string(desktop-detected_dsh_.begin()));
            notice_=L"DSH 桌面版已授权，可保存或导入模型。";
            return;
        }
        const bool selected=reachable==1 || detected_dsh_.size()==1;
        const bool restored=!selected && narrow(fields_.at("dshProfile")).starts_with("detected:");
        if (selected) select_dsh_profile("detected:0");
        else if (restored) select_dsh_profile(active_dsh_profile_);
        notice_=detected_dsh_.empty()?L"未找到 DSH 配置，可手动添加。":
            L"找到 "+std::to_wstring(detected_dsh_.size())+L" 份配置，"+
            std::to_wstring(reachable)+L" 份可连接。可从下拉列表选择。";
        if (std::ranges::any_of(detected_dsh_,[](const Json& row){return row.value("setupRequired",false);}))
            notice_=L"已找到 DSH 桌面版。点击「自动授权」即可安装接入插件并验证连接。";

    }
    void detect_dsh_profiles() {
        call("cluster_detect_dsh_connection",paths(),[this](Json candidates) {
            show_dsh_detection(std::move(candidates));
        });
    }
    bool dsh_draft_needs_authorization() const {
        return std::ranges::any_of(detected_dsh_,[this](const Json& row){
            return row.value("setupRequired",false) && fields_.at("configPath").empty() &&
                _wcsicmp(title(row,"authPath").c_str(),fields_.at("authPath").c_str())==0;
        });
    }
    void authorize_desktop() {
        job([cluster=cluster_,input=paths()] {
            fatfish::authorize_dsh_desktop();
            return cluster.invoke("cluster_detect_dsh_connection",input);
        },[this](Json candidates) { show_dsh_detection(std::move(candidates),true); });
        notice_=L"正在授权。若 DSH 仍在运行，请从它的「应用」菜单退出，肥鱼重工会继续安装。";
        redraw();
    }
    bool copy_text(const std::wstring& value) {
        const auto bytes=(value.size()+1)*sizeof(wchar_t);
        const auto buffer=GlobalAlloc(GMEM_MOVEABLE,bytes);
        if (!buffer) return false;
        if (auto* text=GlobalLock(buffer)) {
            memcpy(text,value.c_str(),bytes);
            GlobalUnlock(buffer);
        } else {
            GlobalFree(buffer);
            return false;
        }
        if (!OpenClipboard(window)) {
            GlobalFree(buffer);
            return false;
        }
        const bool copied=EmptyClipboard() && SetClipboardData(CF_UNICODETEXT,buffer);
        CloseClipboard();
        if (!copied) GlobalFree(buffer);
        return copied;
    }
    bool copy_agent_setup() {
        if (current_queue_.empty()) throw std::runtime_error("请先选择工作队列");
        return copy_team_setup(true);
    }
    void load_team_settings() {
        team_settings_=cluster_.invoke("team_get_settings");
        fields_["team.totalConcurrency"]=std::to_wstring(team_settings_.at("totalConcurrency").get<int>());
    }
    bool copy_team_setup(bool bind_queue=false) {
        auto setup=fatfish::team_prompt("principal");
        if (bind_queue) setup="Available work queueId="+current_queue_+". Use this queue only if you decide to delegate or are continuing work already delegated on it.\n\n"+setup;
        if (http_) {
            const auto url=http_->url();const auto team_url=url.substr(0,url.size()-4)+"/team";
            setup="FatFishBox principal MCP: "+team_url+". Register this team endpoint for principal decision tools. An existing /mcp connection also supports team_* with a larger tool catalog.\n\n"+setup;
        } else setup="Principal stdio entry point: FatFishBox.exe --team-mcp.\n\n"+setup;
        const bool copied=copy_text(widen(setup));notice_=copied?L"已复制详细主代理提示词；粘贴后直接描述任务":L"剪贴板暂不可用";redraw();return copied;
    }
    void local_snapshot() {
        ++snapshot_generation_;
        try {
            if (current_queue_.empty()) {
                current_queue_=cluster_.invoke("cluster_desktop_queue").at("queueId").get<std::string>();
                fields_["queueId"]=widen(current_queue_);
            }
            auto snapshot=cluster_.for_queue(current_queue_).desktop_snapshot();
            snapshot["teamQueue"]=cluster_.invoke("team_get_queue",{{"queueId",current_queue_}});
            queues_=snapshot.at("queues");
            if (!session_sync_at_) apply_sessions(snapshot);
            settings_=std::move(snapshot.at("settings"));
            if (team_settings_.empty()) load_team_settings();
            update_pools();
        } catch (const std::exception& e) { fatfish::diagnostics::caught(); notice_ = widen(e.what()); }
    }
    void switch_queue(const std::string& queue) {
        if (current_queue_==queue) return;
        current_queue_=cluster_.invoke("cluster_desktop_queue",{{"queueId",queue}}).at("queueId").get<std::string>();
        fields_["queueId"]=widen(current_queue_);
        viewport(List::teams).offset=0;
        viewport(List::running).offset=0;
        viewport(List::pending).offset=0;
        viewport(List::processed).offset=0;
        selected_=nullptr;
        clear_result();
        session_sync_at_=0;
        running_=pending_=processed_=Json::array();
        overview_=Json::object();
        local_snapshot();
        if (sessions_worker_.joinable()) refresh_requested_=true;
        else refresh_sessions_automatically();
        redraw();
    }
    void apply_sessions(Json& snapshot) {
        if (snapshot.at("queueId")!=current_queue_) return;
        queue_team_=snapshot.value("teamQueue",Json::object());
        queues_=std::move(snapshot.at("queues"));
        const auto replace=[&](List list,Json& rows,const char* key) {
            auto& next=snapshot.at(key);
            auto& offset=viewport(list).offset;
            const auto first=static_cast<std::size_t>(std::lround(offset));
            if (first>0 && first<rows.size()) {
                const auto& id=rows.at(first).at("id");
                const auto same=std::ranges::find_if(next,[&](const Json& row){return row.at("id")==id;});
                if (same!=next.end()) offset=static_cast<double>(same-next.begin());
            }
            rows=std::move(next);
        };
        replace(List::running,running_,"running");
        replace(List::pending,pending_,"pending");
        replace(List::processed,processed_,"processed");
        overview_=std::move(snapshot.at("overview"));
        if (page_=="detail" && selected_.is_object()) {
            for (const auto* list:{&running_,&pending_,&processed_}) {
                const auto current=std::ranges::find_if(*list,[&](const Json& row){return row.at("id")==selected_.at("id");});
                if (current==list->end()) continue;
                const bool changed=selected_.at("resultVersion")!=current->at("resultVersion") ||
                    selected_.value("reviewState","")!=current->value("reviewState","");
                selected_=*current;
                if (changed) read_detail_result();
                break;
            }
        }
    }
    void update_pools() {
        account_models_.clear();
        for (const auto& [id,account]:settings_.at("accounts").items())
            account_models_.try_emplace(id);
        for (const auto& [id,pool]:settings_.at("pools").items())
            account_models_.at(pool.at("provider").get<std::string>()).push_back(id);
        std::erase_if(expanded_accounts_,[&](const auto& id){return !account_models_.contains(id);});
        if (!pools_initialized_ && !account_models_.empty()) {
            for (const auto& [account,models]:account_models_) if (std::ranges::any_of(models,[&](const auto& key){return settings_.at("pools").at(key).value("enabled",false);})) expanded_accounts_.insert(account);
            pools_initialized_=true;
        }
    }
    void reload() { local_snapshot(); redraw(); }
    void nav(std::string to) {
        if (page_=="detail" && to!="detail") clear_result();
        ComboBox::dismiss(model_);
        TextBox::cancel_editing(model_,model_.focused);
        model_.ui.editor_focus=none;
        surrogate_=0;
        if (to=="onboarding") {wizard_step_=0;wizard_copied_=false;load_connection();}
        page_ = std::move(to);
        model_.focused = none;
        model_.hovered = none;
        model_.pressed = none;
        notice_.clear();
        if (page_ == "connection") {load_team_settings();load_connection();}
        redraw();
        if (page_=="queues") local_snapshot();
        if (page_=="sessions") refresh_sessions_automatically();
    }
    void clear_result() {
        ++detail_generation_;
        output_.clear();
        failure_=Json::object();
        detail_read_error_.clear();
        detail_from_history_=false;
        result_loaded_=false;
        result_loading_=false;
    }
    void start_detail_read() {
        if (detail_worker_.joinable()) return;
        const auto scoped=cluster_.for_queue(current_queue_);
        const Json input{{"sessionId",selected_.at("id")}};
        const auto version=selected_.at("resultVersion");
        detail_worker_generation_=detail_generation_;
        detail_worker_=std::jthread([this,scoped,input,version](std::stop_token stop) {
            try {
                auto reply=scoped.invoke("cluster_read_result",input);
                if (reply.at("resultVersion")!=version && !stop.stop_requested()) {
                    auto current=scoped.invoke("cluster_refresh_session",input);
                    if (reply.at("resultVersion")!=current.at("resultVersion"))
                        reply=scoped.invoke("cluster_read_result",input);
                    if (reply.at("resultVersion")!=current.at("resultVersion"))
                        throw std::runtime_error("结果在读取期间发生变化，请重新读取");
                    reply["session"]=std::move(current);
                }
                detail_reply_=std::move(reply);
            } catch (const std::exception& error) { fatfish::diagnostics::caught();
                try { detail_worker_error_=widen(error.what()); }
                catch (...) { fatfish::diagnostics::caught(); detail_worker_error_=L"无法读取会话结果"; }
            }
            catch (...) { fatfish::diagnostics::caught(); detail_worker_error_=L"读取结果失败，详情见 logs 日志"; }
            if (!stop.stop_requested()) PostMessageW(window,detail_finished,0,0);
        });
    }
    bool can_read_result() const {
        return selected_.contains("dshId") || !selected_.value("resultVersion","").empty();
    }
    void read_detail_result() {
        clear_result();
        if (can_read_result()) {
            try { start_detail_read(); result_loading_=true; }
            catch (const std::exception& error) { fatfish::diagnostics::caught(); detail_read_error_=widen(error.what()); }
        }
        redraw();
    }
    std::wstring failure_text() const {
        const auto failure=failure_.empty()?selected_.value("failure",Json::object()):failure_;
        const auto kind=title(failure,"kind");
        const auto status=selected_.value("status","");
        const auto error=title(selected_,"error");
        if (failure.empty() && status!="failed" && status!="interrupted") return {};
        static const std::map<std::wstring,std::wstring> descriptions{
            {L"dispatch",L"派发失败"},{L"error",L"DSH 执行报错"},{L"max-tokens",L"达到 Token 上限"},
            {L"blocked",L"执行受阻"},{L"interrupted",L"执行中断"},{L"forked",L"会话发生分支"},
            {L"policy_violation",L"违反执行策略"},{L"tool_arguments_error",L"工具参数错误"}};
        std::wstring result;
        const auto add_line=[&](std::wstring line) {
            if (line.empty()) return;
            if (!result.empty()) result+=L"\r\n";
            result+=line;
        };
        const auto description=descriptions.find(kind);
        if (description!=descriptions.end()) add_line(description->second);
        else if (!kind.empty()) add_line(kind);
        const auto code=title(failure,"code"),stage=title(failure,"stage"),message=title(failure,"message");
        if (!code.empty()) add_line(L"错误代码  "+code);
        if (!stage.empty()) add_line(L"派发阶段  "+stage);
        add_line(message.empty()?error:message);
        for (const auto& reason:failure.value("policyReasons",Json::array()))
            if (reason.is_string()) add_line(L"策略  "+widen(reason.get_ref<const std::string&>()));
        if (result.empty()) return result_loading_?L"正在读取失败原因…":L"DSH 未记录可显示的失败原因";
        return result;
    }
    void panel(std::string key, Rect box, SurfaceVisual visual = SurfaceVisual::card) {
        Surface surface;
        surface.key = std::move(key);
        surface.kind = SurfaceKind::panel;
        surface.visual = visual;
        if (surface.key != "root") {
            box.top += title_bar_.height();
            box.bottom += title_bar_.height();
        }
        surface.bounds = box;
        surface.header_height = surface.horizontal_padding = surface.bottom_padding = 0;
        model_.ui.surfaces.push_back(std::move(surface));
    }
    Widget& add(std::string key, WidgetKind kind, std::wstring label, float x,float y,float w,float h, std::string surface="root") {
        Widget item;
        item.key = key;
        item.action = std::move(key);
        item.surface = std::move(surface);
        item.area = WidgetArea::absolute;
        y += title_bar_.height();
        item.bounds = {x,y,x+w,y+h};
        item.kind = kind;
        item.label = std::move(label);
        model_.ui.widgets.push_back(std::move(item));
        return model_.ui.widgets.back();
    }
    // A widget added to a child surface: the surface origin already carries the
    // caption offset, so the convenience offset of add() is removed again.
    Widget& add_in(std::string key, WidgetKind kind, std::wstring label, float x,float y,float w,float h,
                   std::string surface) {
        auto& item=add(std::move(key),kind,std::move(label),x,y,w,h,std::move(surface));
        item.bounds.top-=title_bar_.height();
        item.bounds.bottom-=title_bar_.height();
        return item;
    }
    void button_in(std::string key,std::wstring name,float x,float y,float w,bool primary,bool allowed,
                   const std::string& surface) {
        auto& item=add_in(std::move(key),WidgetKind::button,name,x,y,w,32,surface);
        Button(ButtonOptions{.text=std::move(name),.primary=primary,.enabled=allowed && !busy_,.width=w}).apply(item);
    }
    void label_in(std::wstring text,float x,float y,float w,float size,const std::string& surface,
                  ColorToken color=ColorToken::text_secondary) {
        if (w<=0 || text.empty()) return;
        const auto h=std::max(23.f,size*1.45f);
        auto& item=add_in("",WidgetKind::label,L"",x,y,w,h,surface);
        TextBlock({.text=std::move(text),.font_role=FontRole::body,.font_size=size,.wrap=false,.max_lines=1,
            .width=w,.height=h,.foreground=color}).apply(item);
    }
    // A compact notice toast in the bottom-right corner of the content area. It
    // overlays the page instead of pushing it down, can be closed, and expires on
    // its own, so a transient message never reflows the layout it reports about.
    void notice_toast(float x,float right,float page_height) {
        if (notice_.empty() || right-x<240) return;
        const float width=std::min(420.f,right-x);
        InfoBar bar({.title=L"",.message=notice_,.severity=notice_severity_,.is_open=true,.closable=true,
            .icon=true,.close_label=L"关闭"});
        const float bar_height=std::max(44.f,bar.layout(width).height);
        const float height=bar_height+16;
        const float client_height=page_height+title_bar_.height();
        const float top=std::max(title_bar_.height()+8.f,client_height-height-16.f);
        Surface surface;
        surface.key="notice.toast";
        surface.kind=SurfaceKind::panel;
        surface.visual=SurfaceVisual::flyout;
        surface.bounds={right-width,top,right,top+height};
        surface.header_height=surface.horizontal_padding=surface.bottom_padding=0;
        model_.ui.surfaces.push_back(std::move(surface));
        bar.append(model_,"notice.toast","notice.toast",width-8,8);
    }
    void label(std::wstring text,float x,float y,float w,float size=14,std::string surface="root",
               ColorToken color=ColorToken::text_primary,bool strong=false) {
        if (w<=0 || text.empty()) return;
        const auto h=std::max(23.f,size*1.45f);
        auto& item=add("",WidgetKind::label,L"",x,y,w,h,std::move(surface));
        TextBlock({.text=std::move(text),.font_role=strong||size>=20?FontRole::body_strong:FontRole::body,
            .font_size=size,.wrap=false,.max_lines=1,.width=w,.height=h,.foreground=color}).apply(item);
    }
    void button(std::string key,std::wstring name,float x,float y,float w,bool primary=false,bool allowed=true,std::string surface="root") {
        auto& item = add(std::move(key),WidgetKind::button,name,x,y,w,32,std::move(surface));
        Button(ButtonOptions{.text=std::move(name),.primary=primary,.enabled=allowed && !busy_,.width=w}).apply(item);
    }
    void field(std::string key,std::wstring name,float x,float y,float w,const std::string& surface="root") {
        label(std::move(name),x,y,w,13,surface,ColorToken::text_secondary);
        auto& item = add("input."+key,WidgetKind::textbox,L"",x,y+24,w,32,surface);
        item.binding = key;
        TextBox(TextBoxOptions{.text=fields_[key],.enabled=!busy_}).apply(item);
    }
    void combo(std::string key,std::wstring name,float x,float y,float w,std::vector<Choice> options,const std::string& surface="root") {
        label(name,x,y,w,13,surface,ColorToken::text_secondary);
        const auto value=narrow(fields_[key]);
        if (std::ranges::find(options,value,&Choice::key)==options.end()) options.push_back({value,fields_[key]});
        auto& item=add(key,WidgetKind::select,L"",x,y+24,w,32,surface);
        ComboBox({std::move(name),std::move(options),fields_[key],!busy_,w}).apply(item);
    }
    std::vector<Choice> dsh_profile_options() const {
        std::vector<Choice> options;
        for (const auto& [id,profile]:dsh_profiles_.items()) {
            auto name=title(profile,"name");
            if (name.empty()) name=std::filesystem::path(title(profile,"configPath")).stem().wstring();
            if (name.empty()) name=id=="default"?L"原有配置":L"本机授权连接";
            if (id==active_dsh_profile_) name+=L"（当前使用）";
            options.push_back({id,std::move(name)});
        }
        for (std::size_t index=0;index<detected_dsh_.size();++index) {
            const auto& row=detected_dsh_.at(index);
            const auto status=row.value("reachable",false)?L"可连接":row.value("setupRequired",false)?L"待授权":
                row.value("error","")=="未找到本机授权文件"?L"缺少授权":L"无法连接";
            auto name=title(row,"name")+L"（"+status+L"）";
            const auto config=title(row,"configPath");
            if (!config.empty()) name+=L" · "+config;
            options.push_back({"detected:"+std::to_string(index),std::move(name)});
        }
        options.push_back({"new",L"＋ 新建配置"});
        return options;
    }
    void queue_picker(float x,float y,float width,const std::string& surface="root") {
        std::vector<Choice> options;
        for (const auto& queue:queues_) {
            const auto key=queue.at("queueId").get<std::string>();
            options.push_back({key,title(queue,"name")+L" · "+widen(key.substr(0,8))});
        }
        combo("queueId",L"当前队列",x,y,width,std::move(options),surface);
    }
    int list_start(List list,const std::string& surface,Rect box,int total,int capacity,std::wstring name) {
        auto& view=viewport(list);
        view.bounds={box.left,box.top+title_bar_.height(),box.right,box.bottom+title_bar_.height()};
        view.maximum=std::max(0,total-capacity);
        view.offset=std::clamp(view.offset,0.0,view.maximum);
        if (view.maximum>0 && box.bottom-box.top>=16) {
            auto& bar=ScrollBar({.label=std::move(name),.maximum=view.maximum,.value=view.offset,
                .viewport=static_cast<double>(capacity),.length=box.bottom-box.top}).append(model_,surface,view.key);
            bar.area=WidgetArea::absolute;
            bar.bounds={box.right-18,view.bounds.top,box.right-2,view.bounds.bottom};
        }
        return static_cast<int>(std::lround(view.offset));
    }
    void table_row(std::string key,std::string action,float x,float y,float w,const std::string& surface) {
        auto& row=add(std::move(key),WidgetKind::button,L"",x,y,w,row_height-1,surface);
        row.action=std::move(action);
        row.enabled=!busy_;
        row.visual=WidgetVisual::list_view_item;
    }
    std::wstring session_account(const Json& row) const {
        const auto provider=row.value("provider","");
        if (provider.empty()) return L"—";
        const auto accounts=settings_.find("accounts");
        if (accounts!=settings_.end()) {
            const auto account=accounts->find(provider);
            if (account!=accounts->end()) {
                const auto name=title(*account,"name");
                if (!name.empty()) return name;
            }
        }
        return widen(provider);
    }
    void session_section(List list,const Json& rows,float x,float y,float right,float bottom,const std::wstring& heading=L"进行中") {
        const bool running=list==List::running || list==List::teams;
        const bool processed=list==List::processed;
        const std::string surface=list==List::teams?"queue_team":running?"running":"completed";
        const float left=x+16, table_right=right-32;
        const float width=table_right-left;
        const bool time_column=width>=650;
        const float time=table_right-92;
        const float state_width=width>=650?94.f:76.f;
        const float state=(time_column?time-8:table_right)-state_width;
        const float effort_column=state-72;
        const float name_columns=effort_column-left;
        const float account=left+name_columns*.51f;
        const float model=left+name_columns*.76f;
        const int total=int(rows.size());
        const int capacity=std::max(1,int((bottom-y-70)/row_height));
        panel(surface,{x,y,right,bottom});
        const int start=list_start(list,surface,{x+8,y+61,right-7,bottom-8},total,capacity,
            running?L"滚动进行中的会话":processed?L"滚动已确认的会话":L"滚动待处理的会话");
        if (running) label(heading,left,y+11,width-125,17,surface,ColorToken::text_primary,true);
        else {
            const auto headers=completed_tabs_.measure_headers(width-125,[](std::wstring_view name){return 15.f*float(name.size());});
            const auto first=model_.ui.widgets.size();
            completed_tabs_.append_headers(model_,surface,"completed.tabs",headers);
            const float top=y+3+title_bar_.height();
            for (std::size_t i=0;i<headers.items.size();++i) {
                const auto bounds=headers.items[i].bounds;
                auto& widget=model_.ui.widgets[first+i];
                widget.area=WidgetArea::absolute;
                widget.bounds={left+bounds.left,top,left+bounds.right,top+bounds.bottom};
            }
            if (!processed && !headers.items.empty() && std::ranges::any_of(rows,[](const Json& row){return row.value("handoffClaimed",false);})) {
                const auto hint=left+headers.items.back().bounds.right+12;
                label(L"1 条已领取",hint,y+15,table_right-125-hint,12,surface,ColorToken::text_secondary);
            }
        }
        const int end=std::min(start+capacity,total);
        label(total>capacity?std::to_wstring(start+1)+L"–"+std::to_wstring(end)+L" / "+std::to_wstring(total):
            std::to_wstring(total)+L" 个会话",table_right-113,y+15,113,12,surface,ColorToken::text_secondary);
        constexpr auto quiet=ColorToken::text_tertiary;
        label(L"会话",left,y+42,account-left-12,12,surface,quiet);
        label(L"账号",account,y+42,model-account-8,12,surface,quiet);
        label(L"模型",model,y+42,effort_column-model-8,12,surface,quiet);
        label(L"推理强度",effort_column,y+42,state-effort_column-8,12,surface,quiet);
        label(L"状态",state,y+42,state_width,12,surface,quiet);
        if (time_column) label(running?L"最近更新":L"完成时间",time,y+42,92,12,surface,quiet);
        if (!total) label(running?L"当前没有进行中的会话":processed?L"当前没有已确认的会话":L"当前没有待处理的会话",
            left,y+73,width,14,surface,ColorToken::text_secondary);
        for (int i=start;i<end;++i) {
            const auto& row=rows.at(i);
            const float line=y+61+float(i-start)*row_height;
            const auto action="row."+std::to_string(visible_sessions_.size());
            visible_sessions_.push_back(row);
            table_row("session."+row.at("id").get<std::string>(),action,x+8,line,table_right-x,surface);
            label(title(row,"title"),left,line+7,account-left-12,14,surface);
            label(session_account(row),account,line+7,model-account-8,13,surface,ColorToken::text_secondary);
            auto model_name=title(row,"model");
            if (model_name.empty()) model_name=L"—";
            label(std::move(model_name),model,line+7,effort_column-model-8,13,surface,ColorToken::text_secondary);
            const auto effort=title(row,"effort");
            label(effort.empty()?L"—":effort,effort_column,line+7,state-effort_column-8,13,surface,ColorToken::text_secondary);
            label((row.value("stale",false)?L"◌ ":L"● ")+status(row),state,line+7,state_width,12,surface,status_color(row));
            if (time_column) label(local_stamp(row.value(running?"updated":"completed",std::int64_t(0))),
                time,line+7,92,12,surface,ColorToken::text_secondary);
        }
    }
    void session_page(float x,float right,float h) {
        const auto queue_width=std::min(350.f,(right-x)*.40f);
        queue_picker(x,57,queue_width);
        button("copy_agent_setup",L"复制主代理提示词",right-144,81,144,false,!current_queue_.empty());
        if (!sessions_error_.empty()) label(L"同步失败 · "+sessions_error_,right-340,27,340,12,"root",ColorToken::status_warning);
        visible_sessions_.clear();
        const auto usage=overview_.value("usage",Json::object());
        const auto total=usage.value("today",Json::object());
        const auto input=total.value("uncachedInputTokens",0.0), read=total.value("cacheReadTokens",0.0);
        const auto output=total.value("outputTokens",0.0), write=total.value("cacheWriteTokens",0.0);
        const auto billed=input+read+write;
        const auto hourly=usage.value("hourlyTokens",Json(nullptr));
        const auto amount=[&](double tokens) {
            return usage.value("todaySampled",0)>0 || !usage.value("missing",0)?compact_tokens(tokens):std::wstring(L"—");
        };
        const std::array<std::pair<const wchar_t*,std::wstring>,5> values{{
            {L"今日平均每小时",hourly.is_number()?compact_tokens(hourly.get<double>())+L" Token/h":L"—"},
            {L"今日未缓存输入",amount(input)},{L"今日输出",amount(output)},
            {L"今日缓存读取",amount(read)},{L"今日缓存命中",billed>0?fixed3(read*100/billed)+L"%":L"—"}
        }};
        panel("usage",{x,121,right,185.f});
        const float usable=right-x-32, first=usable*.29f, cell=(usable-first)/4;
        for (std::size_t i=0;i<values.size();++i) {
            const float left=x+16+(i?first+float(i-1)*cell:0);
            const float width=(i?cell:first)-8;
            label(values[i].first,left,133.f,width,12,"usage",ColorToken::text_secondary);
            label(values[i].second,left,155.f,width,15,"usage",i?ColorToken::text_primary:ColorToken::accent_primary,true);
        }
        float start=198.f;
        constexpr float gap=12;
        const auto team=queue_team_.value("project",Json());
        if (team.is_object()) {
            const float panel_height=std::clamp((h-264)*.28f,110.f,170.f);
            queue_team_panel(team,x,start,right,start+panel_height);
            start+=panel_height+gap;
        } else {
            panel("queue_team_hint",{x,start,right,start+54});
            label(L"主代理先判断并行收益，决定使用团队协作时才会在此队列启动。",x+16,start+15,right-x-32,13,"queue_team_hint",ColorToken::text_secondary);
            start+=66;
        }
        const auto visible=[&](const Json& rows) {Json out=Json::array();for (const auto& row:rows) if (row.value("role","")!="lead") out.push_back(row);return out;};
        const auto active_rows=visible(running_),pending_rows=visible(pending_),processed_rows=visible(processed_);
        const float tail=h-30, available=tail-start-gap;
        const float ideal=71+row_height*static_cast<float>(std::clamp(active_rows.size(),std::size_t{1},std::size_t{5}));
        const float active_height=std::min(ideal,std::floor(available*.47f));
        const bool show_processed=completed_tabs_.selected()=="processed";
        if (available<210) {
            button("sessions.active",L"进行中",x,start,92,!compact_completed_);
            button("sessions.completed",L"已完成",x+100,start,92,compact_completed_);
            if (compact_completed_) session_section(show_processed?List::processed:List::pending,show_processed?processed_rows:pending_rows,x,start+38,right,tail);
            else session_section(List::running,active_rows,x,start+38,right,tail);
        } else {
            session_section(List::running,active_rows,x,start,right,start+active_height);
            session_section(show_processed?List::processed:List::pending,show_processed?processed_rows:pending_rows,x,start+active_height+gap,right,tail);
        }
        if (notice_.empty()) {
            auto summary=overview_.value("codexSources",0)>0?
                L"Codex 登记快照 · "+std::to_wstring(overview_.value("codexSessions",0))+L" 个会话":L"";
            if (overview_.value("unreadableCodexSources",0)>0) summary+=summary.empty()?L"部分 Codex 登记不可读":L"  ·  部分登记不可读";
            if (usage.value("missing",0)>0) {
                if (!summary.empty()) summary+=L"  ·  ";
                summary+=usage_busy_?L"正在同步今日 Token 用量":std::to_wstring(usage.value("missing",0))+L" 个会话今日用量未同步";
            }
            label(std::move(summary),x,h-24,right-x,12,"root",ColorToken::text_secondary);
        }
    }
    void queue_team_panel(const Json& p,float x,float top,float right,float bottom) {
        const std::map<std::string,std::wstring> states{{"draft",L"计划草稿"},{"starting",L"启动中"},{"running",L"执行中"},{"finishing",L"等待经理结束"},
            {"paused",L"已暂停"},{"cancelled",L"已取消"},{"completed",L"成果待主代理验收"}};
        const auto state=p.at("status").get<std::string>();
        const auto errors=p.value("runtimeErrors",Json::object());
        auto heading=L"团队协作 · "+(states.contains(state)?states.at(state):widen(state));
        if (!errors.empty()) heading+=L" · 后台异常 "+std::to_wstring(errors.size());
        Json managers=Json::array();std::set<std::string> seen;
        for (const auto* rows:{&running_,&pending_,&processed_}) for (const auto& row:*rows)
            if (row.value("role","")=="lead" && seen.insert(row.at("id").get<std::string>()).second) managers.push_back(row);
        session_section(List::teams,managers,x,top,right,bottom,heading);
    }
    static constexpr float settings_top=64;
    struct SettingsRow {
        std::wstring header, description;
        Size content{};
        std::function<void(const std::string&)> build;
    };
    struct SettingsGroup {
        std::string id;
        std::wstring title, description, icon;
        std::vector<SettingsRow> rows;
    };
    // Widgets hosted by a SettingsCard content slot: the slot is a transparent
    // child panel, so the widgets use its local coordinates.
    void text_in(const std::string& key,float x,float y,float w,const std::string& surface) {
        auto& item=add_in("input."+key,WidgetKind::textbox,L"",x,y,w,32,surface);
        item.binding=key;
        TextBox(TextBoxOptions{.text=fields_[key],.enabled=!busy_}).apply(item);
    }
    void combo_in(const std::string& key,float x,float y,float w,std::vector<Choice> options,
                  const std::string& surface) {
        const auto value=narrow(fields_[key]);
        if (std::ranges::find(options,value,&Choice::key)==options.end()) options.push_back({value,fields_[key]});
        auto& item=add_in(key,WidgetKind::select,L"",x,y,w,32,surface);
        ComboBox({L"",std::move(options),fields_[key],!busy_,w}).apply(item);
    }
    SettingsCardOptions settings_header_options(const SettingsGroup& group) const {
        SettingsCardOptions options;
        options.header=group.title;
        options.description=group.description;
        options.header_icon=group.icon;
        options.click_enabled=true;
        options.enabled=!busy_;
        options.action_icon=expanded_settings_.value(group.id,false)?L"\uE70E":L"\uE70D";
        return options;
    }
    SettingsCardOptions settings_row_options(const SettingsRow& row) const {
        SettingsCardOptions options;
        options.header=row.header;
        options.description=row.description;
        options.content=row.content;
        options.enabled=!busy_;
        return options;
    }
    // Sections are a clickable header card followed by one SettingsCard per row.
    // The header is composed here instead of with SettingsExpander: the expander
    // header paints a stray vertical accent segment at its trailing edge.
    float settings_group_height(const SettingsGroup& group,float width) const {
        float height=SettingsCard(settings_header_options(group)).layout(width).height;
        if (expanded_settings_.value(group.id,false))
            for (const auto& row:group.rows) height+=SettingsCard(settings_row_options(row)).layout(width).height;
        return height;
    }
    float settings_group(const SettingsGroup& group,float x,float y,float width) {
        const SettingsCard header(settings_header_options(group));
        const auto header_height=header.layout(width).height;
        header.append(model_,"settings.viewport","settings."+group.id+".header",x,y+title_bar_.height(),width);
        float top=y+header_height;
        if (expanded_settings_.value(group.id,false)) {
            std::size_t index=0;
            for (const auto& row:group.rows) {
                const SettingsCard card(settings_row_options(row));
                const auto height=card.layout(width).height;
                const auto placement=card.append(model_,"settings.viewport",
                    "settings."+group.id+"."+std::to_string(index++),x,top+title_bar_.height(),width);
                if (row.build && !placement.content_surface.empty()) row.build(placement.content_surface);
                top+=height;
            }
        }
        return top-y;
    }
    std::vector<SettingsGroup> settings_groups() {
        fields_["appearance.theme"]=widen(appearance_.theme);
        fields_["appearance.backdrop"]=widen(appearance_.backdrop);
        const bool ready=!dsh_draft_needs_authorization();
        std::vector<SettingsGroup> groups;
        SettingsGroup appearance;
        appearance.id="appearance";
        appearance.title=L"外观";
        appearance.description=L"主题与窗口材质";
        appearance.icon=L"\uE790";
        appearance.rows.push_back({.header=L"主题模式",.description=L"跟随系统时使用 Windows 的浅色或深色设置",
            .content={220,32},.build=[this](const std::string& surface) {
                combo_in("appearance.theme",0,0,220,{{"system",L"跟随系统"},{"light",L"浅色"},{"dark",L"深色"}},surface);
            }});
        appearance.rows.push_back({.header=L"窗口材质",.description=backdrop_capable_?
            L"Mica、Mica 替代和亚克力由 Windows 合成；切换后立即生效":L"当前系统不支持系统材质，窗口保持不透明",
            .content={220,32},.build=[this](const std::string& surface) {
                combo_in("appearance.backdrop",0,0,220,{{"mica",L"Mica"},{"mica_alt",L"Mica 替代"},
                    {"acrylic",L"亚克力"},{"opaque",L"不透明"}},surface);
            }});
        groups.push_back(std::move(appearance));
        SettingsGroup general;
        general.id="general";
        general.title=L"常规";
        general.description=L"关闭行为、并发和引导";
        general.icon=L"\uE713";
        general.rows.push_back({.header=L"关闭窗口时",.description=L"关闭按钮的行为",.content={200,32},
            .build=[this](const std::string& surface) {
                combo_in("closeBehavior",0,0,200,
                    {{"ask",L"每次询问"},{"tray",L"进入托盘"},{"exit",L"直接退出"}},surface);
            }});
        general.rows.push_back({.header=L"最大并发数量",.description=L"默认 20 · 含项目经理 · 不停止在途任务",
            .content={236,32},.build=[this](const std::string& surface) {
                text_in("team.totalConcurrency",0,0,136,surface);
                button_in("save_team",L"保存",144,0,92,true,true,surface);
            }});
        general.rows.push_back({.header=L"使用引导",.description=L"重新查看连接、模型和队列的设置步骤",
            .content={172,32},.build=[this](const std::string& surface) {
                button_in("nav.onboarding",L"重新进入使用引导",0,0,172,false,true,surface);
            }});
        groups.push_back(std::move(general));
        SettingsGroup dsh;
        dsh.id="dsh";
        dsh.title=L"DSH 连接";
        dsh.description=L"支持 DSH "+widen(fatfish::supported_dsh_version);
        dsh.icon=L"\uE774";
        dsh.rows.push_back({.header=L"连接配置",.description=L"选择已保存的连接或自动识别",
            .content={364,32},.build=[this](const std::string& surface) {
                combo_in("dshProfile",0,0,260,dsh_profile_options(),surface);
                button_in("detect_dsh",L"自动识别",268,0,96,false,true,surface);
            }});
        dsh.rows.push_back({.header=L"配置名称",.description=L"显示在连接列表里的名称",.content={320,32},
            .build=[this](const std::string& surface) {text_in("dshName",0,0,320,surface);}});
        dsh.rows.push_back({.header=L"DSH 配置文件",.description=L"DSH 配置文件的完整路径",.content={360,32},
            .build=[this](const std::string& surface) {text_in("configPath",0,0,360,surface);}});
        dsh.rows.push_back({.header=L"本机授权文件",.description=L"留空时跟随配置文件",.content={360,32},
            .build=[this](const std::string& surface) {text_in("authPath",0,0,360,surface);}});
        dsh.rows.push_back({.header=L"连接测试",.description=L"验证本机 DSH 授权文件是否可用",
            .content={308,32},.build=[this,ready](const std::string& surface) {
                button_in("test_dsh",L"测试连接",0,0,96,false,ready,surface);
                button_in("check_dsh_version",L"检测版本",104,0,96,false,ready,surface);
                if (std::ranges::any_of(detected_dsh_,[](const Json& row){return row.value("setupRequired",false);}))
                    button_in("authorize_dsh_desktop",L"自动授权",208,0,100,true,true,surface);
            }});
        dsh.rows.push_back({.header=L"导入与保存",.description=L"导入会读取 DSH 的账号、模型目录和当前连接",
            .content={236,32},.build=[this,ready](const std::string& surface) {
                button_in("import",page_=="onboarding"?L"导入并继续":L"导入并启用",0,0,116,true,ready,surface);
                button_in("save_connection",L"保存并启用",124,0,112,false,ready,surface);
            }});
        groups.push_back(std::move(dsh));
        return groups;
    }
    void connection_page(float x,float right,float h) {
        const float width=right-x;
        const float about_width=std::clamp(width*.30f,158.f,310.f);
        const float column_right=right-about_width-14;
        // The scroll-bar gutter is reserved even while the list fits, so the
        // cards keep one width and the layout never jumps when it becomes
        // scrollable.
        const float settings_right=column_right-16.f;
        const float settings_width=settings_right-x;
        const float viewport_top=settings_top;
        const float viewport_bottom=std::max(viewport_top+1,h-29);
        const float viewport_height=viewport_bottom-viewport_top;
        const auto groups=settings_groups();
        std::vector<float> heights;
        float extent=0;
        for (const auto& group:groups) {
            const auto height=settings_group_height(group,settings_width);
            heights.push_back(height);
            extent+=height+8;
        }
        auto& view=viewport(List::settings);
        view.bounds={x,viewport_top+title_bar_.height(),column_right,viewport_bottom+title_bar_.height()};
        view.maximum=std::max(0.f,extent-viewport_height)/row_height;
        view.offset=std::clamp(view.offset,0.0,view.maximum);
        // The sections are child surfaces, so the list applies the offset to
        // their positions instead of relying on a surface scroll.
        const float scroll=static_cast<float>(view.offset)*row_height;
        // The clip extends past the cards: a card that ends exactly on the clip edge
        // has its right border and shadow cut into a hard vertical line.
        panel("settings.viewport",{x,viewport_top,settings_right+12,viewport_bottom},SurfaceVisual::transparent);
        model_.ui.surfaces.back().kind=SurfaceKind::page;
        if (view.maximum>0) {
            auto& bar=ScrollBar({.label=L"滚动设置",.maximum=view.maximum,.value=view.offset,
                .viewport=viewport_height/row_height,.length=viewport_height}).append(model_,"root",view.key);
            bar.area=WidgetArea::absolute;
            bar.bounds={settings_right+2,viewport_top,settings_right+18,viewport_bottom};
        }
        const bool narrow=settings_width<640;
        float y=viewport_top;
        for (std::size_t index=0;index<groups.size();++index) {
            settings_group(groups[index],x,y-scroll,settings_right-x);
            y+=heights[index]+8;
        }
        if (narrow) label_in(L"窗口较窄时，设置卡片会把控件换行显示。",16,extent+16,
            std::max(80.f,settings_right-x-32),12,"settings.viewport",ColorToken::text_tertiary);

        const float about_left=right-about_width;
        const float text_width=about_width-36;
        const bool narrow_about=about_width<205.f;
        const float description_height=narrow_about?144.f:84.f;
        panel("about",{about_left,64,right,224+description_height+12});
        if (logo_ && logo_->status()==ImageStatus::ready) {
            auto& image=add("about.logo",WidgetKind::label,L"",about_left+18,84,64,64,"about");
            Image({.source=logo_,.width=64,.height=64,.description=L"肥鱼重工图标"}).apply(image);
        }
        label(L"肥鱼重工",about_left+18,162,text_width,20,"about",ColorToken::text_primary,true);
        label(L"版本 "+widen(FATFISHBOX_VERSION),about_left+18,193,text_width,13,"about",ColorToken::text_secondary);
        auto& description=add("about.description",WidgetKind::label,L"",about_left+18,224,text_width,description_height,"about");
        TextBlock({.text=L"用于管理 DeepSeek Harness 的账号与模型池，按队列派发会话、跟踪结果和返修，并通过本机 MCP 接入 Agent。",
            .font_role=FontRole::body,.font_size=13,.wrap=true,.max_lines=narrow_about?8u:5u,.width=text_width,.height=description_height,
            .foreground=ColorToken::text_secondary}).apply(description);
    }
    void connection_fields(float left,float edge,float body,const std::string& surface="root") {
        const float form=edge-left;
        const bool ready=!dsh_draft_needs_authorization();
        combo("dshProfile",L"连接配置",left,body+4,form-108,dsh_profile_options(),surface);
        button("detect_dsh",L"自动识别",edge-100,body+28,100,false,true,surface);
        field("dshName",L"配置名称",left,body+62,form,surface);
        field("configPath",L"DSH 配置文件",left,body+120,form,surface);
        field("authPath",L"本机授权文件（留空时跟随配置）",left,body+178,form,surface);
        button("test_dsh",L"测试连接",left,body+242,90,false,ready,surface);
        if (std::ranges::any_of(detected_dsh_,[](const Json& row){return row.value("setupRequired",false);}))
            button("authorize_dsh_desktop",L"自动授权",edge-100,body+242,100,true,true,surface);
        label(L"支持 DSH "+widen(fatfish::supported_dsh_version),left,body+283,form-130,12,surface,ColorToken::text_secondary);
        button("check_dsh_version",L"检测 DSH 版本",edge-120,body+279,120,false,ready,surface);
        button("import",page_=="onboarding"?L"导入并继续":L"导入并启用",left,body+324,104,true,ready,surface);
        button("save_connection",L"保存并启用",edge-104,body+324,104,false,ready,surface);
    }
    void queues_page(float x,float right,float) {
        const float left=x+20,edge=right-20,form=edge-left;
        if (fields_["queueName"].empty()) for (const auto& queue:queues_) if (queue.at("queueId")==current_queue_) fields_["queueName"]=title(queue,"name");
        panel("queue.selection",{x,64,right,153});
        queue_picker(left,77,form,"queue.selection");
        panel("queue.create",{x,165,right,262});
        field("newQueueName",L"创建队列",left,181,form-116,"queue.create");
        button("create_queue",L"创建",edge-100,205,100,true,true,"queue.create");
        const bool legacy=std::ranges::any_of(queues_,[&](const Json& q){return q.at("queueId")==current_queue_ && q.value("legacy",false);});
        const auto project=queue_team_.value("project",Json());
        const bool active_team=project.is_object() || queue_team_.value("drainingProject",Json()).is_object();
        panel("queue.edit",{x,274,right,397});
        field("queueName",L"修改当前队列名称",left,288,form-116,"queue.edit");
        button("rename_queue",L"保存名称",edge-100,312,100,false,!current_queue_.empty(),"queue.edit");
        button("delete_queue",L"删除队列",left,353,100,false,!legacy && !active_team && running_.empty(),"queue.edit");
        label(legacy?L"历史队列保留原有记录。":active_team || !running_.empty()?L"执行中的队列暂不能删除。":L"删除只移除队列入口，历史记录仍会保留。",left+114,358,form-114,12,"queue.edit",ColorToken::text_secondary);
        label(L"共 "+std::to_wstring(queues_.size())+L" 个队列 · 切换队列不会停止正在执行的任务",x+4,412,right-x-8,12,"root",ColorToken::text_secondary);
    }
    struct PoolModel {
        std::string id;
        std::wstring name, description, effort;
        std::vector<Choice> efforts;
        bool enabled=false, retired=false;
    };
    struct PoolAccount {
        std::string id;
        std::wstring name, summary;
        std::vector<PoolModel> models;
    };
    // A model that the provider no longer lists in the last imported catalog.
    bool model_retired(const std::string& provider,const std::string& model) const {
        const auto roster=settings_.value("modelCatalog",Json::object());
        const auto group=roster.find(provider);
        if (group==roster.end() || !group->is_array()) return false;
        return std::ranges::none_of(*group,[&](const Json& id){return id==model;});
    }
    std::vector<PoolAccount> pool_accounts() const {
        std::vector<PoolAccount> accounts;
        const auto& pools=settings_.at("pools");
        for (const auto& [account,models]:account_models_) {
            PoolAccount card;
            card.id=account;
            const auto& row=settings_.at("accounts").at(account);
            card.name=title(row,"name");
            if (card.name.empty()) card.name=widen(account);
            std::size_t enabled=0,retired=0;
            for (const auto& id:models) {
                const auto& pool=pools.at(id);
                const bool on=pool.value("enabled",false);
                if (on) ++enabled;
                if (enabled_models_only_ && !on) continue;
                PoolModel model;
                model.id=id;
                model.name=title(pool,"name");
                if (model.name.empty()) model.name=widen(pool.value("model",""));
                model.enabled=on;
                model.retired=model_retired(pool.value("provider",""),pool.value("model",""));
                if (model.retired) ++retired;
                const auto saved=pool.value("effort","");
                model.effort=widen(saved);
                model.efforts.push_back({"",L"默认思考强度"});
                for (const auto& option:pool.value("efforts",Json::array()))
                    if (option.is_string())
                        model.efforts.push_back({option.get<std::string>(),widen(option.get<std::string>())});
                if (std::ranges::find(model.efforts,saved,&Choice::key)==model.efforts.end())
                    model.efforts.push_back({saved,widen(saved)+L"（已下架）",false});
                model.description=std::wstring(on?L"已启用 · 自动分配":L"已停用")+L" · "+widen(pool.value("model",""));
                if (model.retired) model.description+=L" · 已下架";
                card.models.push_back(std::move(model));
            }
            if (enabled_models_only_ && card.models.empty()) continue;
            card.summary=std::to_wstring(models.size())+L" 个模型 · "+std::to_wstring(enabled)+L" 个已启用";
            if (retired) card.summary+=L" · "+std::to_wstring(retired)+L" 个已下架";
            accounts.push_back(std::move(card));
        }
        return accounts;
    }
    SettingsCardOptions pool_header_options(const PoolAccount& account) const {
        SettingsCardOptions options;
        options.header=account.name;
        options.description=account.summary;
        options.header_icon=L"\uE716";
        options.content={104,32};
        options.click_enabled=true;
        options.enabled=!busy_;
        options.action_icon=expanded_accounts_.contains(account.id)?L"\uE70E":L"\uE70D";
        return options;
    }
    SettingsCardOptions pool_row_options(std::wstring header,std::wstring description,Size content) const {
        SettingsCardOptions options;
        options.header=std::move(header);
        options.description=std::move(description);
        options.content=content;
        options.enabled=!busy_;
        return options;
    }
    void pool_model_content(const PoolModel& model,const std::string& surface) {
        // The enable control is a CheckBox owned by the host widget list: a
        // component appended into a library-created content panel carries its own
        // caption offset and does not share the slot's hit geometry, so the card
        // would show a switch that cannot be clicked.
        auto& enable=add_in("schedule.enabled."+model.id,WidgetKind::checkbox,L"",0,0,132,32,surface);
        CheckBox({.text=L"启用",.state=model.enabled?CheckState::checked:CheckState::unchecked,.enabled=!busy_,
            .width=132}).apply(enable);
        auto& choice=add_in("schedule.effort."+model.id,WidgetKind::select,L"",140,0,160,32,surface);
        ComboBox({L"思考强度",model.efforts,model.effort,!busy_,160}).apply(choice);
        button_in("pool.delete."+model.id,L"删除",308,0,92,false,true,surface);
    }
    void pool_rename_content(const std::string& account,const std::wstring& name,const std::string& surface) {
        const auto key="accountName."+account;
        auto& draft=fields_[key];
        if (draft.empty()) draft=name;
        auto& box=add_in("input."+key,WidgetKind::textbox,L"",0,0,196,32,surface);
        box.binding=key;
        TextBox(TextBoxOptions{.text=draft,.enabled=!busy_}).apply(box);
        button_in("account.rename."+account,L"保存",204,0,96,false,true,surface);
    }
    void pool_add_content(const std::string& account,const std::string& surface) {
        const auto key="newModel."+account;
        auto& box=add_in("input."+key,WidgetKind::textbox,L"",0,0,196,32,surface);
        box.binding=key;
        TextBox(TextBoxOptions{.text=fields_[key],.enabled=!busy_}).apply(box);
        button_in("account.add."+account,L"添加",204,0,96,false,true,surface);
    }
    // Height of one account block: header card plus, when expanded, the rename,
    // model and add-model cards.
    float pool_account_height(const PoolAccount& account,float width) const {
        float height=SettingsCard(pool_header_options(account)).layout(width).height;
        if (!expanded_accounts_.contains(account.id)) return height;
        height+=SettingsCard(pool_row_options(L"账号名称",L"只修改在本机显示的名称，不影响 DSH",{300,32})).layout(width).height;
        for (const auto& model:account.models)
            height+=SettingsCard(pool_row_options(model.name,model.description,{400,32})).layout(width).height;
        height+=SettingsCard(pool_row_options(L"添加模型",L"登记 DSH 目录里还没有的模型 ID",{400,32})).layout(width).height;
        return height;
    }
    // Appends one account block and returns the rows that were actually added, so
    // the caller only spends content-builders on cards that exist.
    float pool_account(const PoolAccount& account,float x,float y,float width) {
        const auto header=SettingsCard(pool_header_options(account));
        const auto header_height=header.layout(width).height;
        const auto header_placement=header.append(model_,"pools.viewport","account."+account.id+".header",
            x,y+title_bar_.height(),width);
        if (!header_placement.content_surface.empty())
            button_in("account.delete."+account.id,L"删除账号",0,0,104,false,true,header_placement.content_surface);
        float top=y+header_height;
        if (!expanded_accounts_.contains(account.id)) return header_height;
        std::size_t serial=0;
        const auto row=[&](std::wstring title,std::wstring description,Size content,
                           const std::function<void(const std::string&)>& build) {
            const SettingsCard card(pool_row_options(std::move(title),std::move(description),content));
            const auto height=card.layout(width).height;
            const auto placement=card.append(model_,"pools.viewport",
                "account."+account.id+".row."+std::to_string(serial++),x,top+title_bar_.height(),width);
            if (build && !placement.content_surface.empty()) build(placement.content_surface);
            top+=height;
        };
        row(L"账号名称",L"只修改在本机显示的名称，不影响 DSH",{300,32},
            [this,id=account.id,name=account.name](const std::string& surface) {pool_rename_content(id,name,surface);});
        for (const auto& model:account.models)
            row(model.name,model.description,{400,32},
                [this,&model](const std::string& surface) {pool_model_content(model,surface);});
        row(L"添加模型",L"登记 DSH 目录里还没有的模型 ID",{400,32},
            [this,id=account.id](const std::string& surface) {pool_add_content(id,surface);});
        return top-y;
    }
    void pools_section(float x,float top,float right,float bottom) {
        const auto accounts=pool_accounts();
        auto& view=viewport(List::all_pools);
        // The scroll-bar gutter is reserved even while the list fits, so the cards
        // keep one width and the layout never jumps when it becomes scrollable.
        const float edge=right-18.f;
        const float width=edge-x;
        std::vector<float> heights;
        float extent=0;
        for (const auto& account:accounts) {
            const auto height=pool_account_height(account,width);
            heights.push_back(height);
            extent+=height+10;
        }
        view.bounds={x,top+title_bar_.height(),right,bottom+title_bar_.height()};
        view.maximum=std::max(0.f,extent-(bottom-top))/row_height;
        view.offset=std::clamp(view.offset,0.0,view.maximum);
        // The account cards are child surfaces, so the list applies the offset to
        // their positions instead of relying on a surface scroll.
        const float scroll=float(view.offset)*row_height;
        // The clip extends past the cards for the same reason as the settings list.
        panel("pools.viewport",{x,top,edge+12,bottom},SurfaceVisual::transparent);
        model_.ui.surfaces.back().kind=SurfaceKind::page;
        if (view.maximum>0) {
            auto& bar=ScrollBar({.label=L"滚动账号与模型",.maximum=view.maximum,.value=view.offset,
                .viewport=(bottom-top)/row_height,.length=bottom-top}).append(model_,"root",view.key);
            bar.area=WidgetArea::absolute;
            bar.bounds={edge+2,top,edge+18,bottom};
        }
        float y=0;
        for (std::size_t index=0;index<accounts.size();++index) {
            pool_account(accounts[index],x,top+title_bar_.height()+y-scroll,width);
            y+=heights[index]+10;
        }
        if (accounts.empty())
            label_in(enabled_models_only_?L"暂无已启用模型，切换到「全部」后再启用。" :
                L"还没有账号。连接 DSH 后点击「从 DSH 导入模型」。",16,18,width-32,13,"pools.viewport");

    }
    void pools_page(float x,float right,float h) {
        const float width=right-x;
        button("import",L"从 DSH 导入模型",right-168,18,168,true);
        constexpr float clear_width=132;
        button("pools.clear",L"清空账号配置",right-176-clear_width,18,clear_width,false,true);
        std::size_t enabled=0,retired=0;
        for (const auto& pool:settings_.at("pools")) {
            if (pool.value("enabled",false)) ++enabled;
            if (model_retired(pool.value("provider",""),pool.value("model",""))) ++retired;
        }
        Segmented filter({.items={{.label=L"全部",.key="all"},{.label=L"仅已启用",.key="enabled"}},.auto_selection=false,
            .enabled=!busy_,.item_width=92,.height=32,.selected_index=enabled_models_only_?1:0});
        const auto first=model_.ui.widgets.size();
        filter.append(model_,"root","pools.segment");
        for (std::size_t i=0;i<2 && first+i<model_.ui.widgets.size();++i) {
            auto& item=model_.ui.widgets[first+i];
            item.area=WidgetArea::absolute;
            item.surface="root";
            item.bounds={x+float(i)*92,64+title_bar_.height(),x+float(i+1)*92,96+title_bar_.height()};
        }
        button("pools.prune",L"清理已下架",right-118,64,118,false,retired>0 && !busy_);
        const bool all_expanded=account_models_.empty() ||
            std::ranges::all_of(account_models_,[&](const auto& entry){return expanded_accounts_.contains(entry.first);});
        button("pools.expand",all_expanded?L"全部收起":L"全部展开",right-126-108,64,108,false,true);
        auto summary=std::to_wstring(account_models_.size())+L" 个账号 · "+std::to_wstring(settings_.at("pools").size())+
            L" 个模型 · "+std::to_wstring(enabled)+L" 个已启用";
        if (retired) summary+=L" · "+std::to_wstring(retired)+L" 个已下架";
        if (enabled_models_only_) summary+=L" · 仅显示已启用";
        label(summary,x,106,width-320,12,"root",ColorToken::text_secondary);
        pools_section(x,128,right,h-30);
    }
    void onboarding_page(float x,float right,float h) {
        const float width=right-x;
        const std::array<std::wstring,4> steps{L"连接 DSH",L"启用模型",L"创建队列",L"开始任务"};
        for (int i=0;i<4;++i) {
            const auto cell=width/4;label((i<wizard_step_?std::wstring(L"✓"):std::to_wstring(i+1))+L"  "+steps[i],x+i*cell,68,cell-6,13,"root",i==wizard_step_?ColorToken::accent_primary:ColorToken::text_tertiary,i==wizard_step_);
        }
        const float bottom=h-85;
        if (wizard_step_==0) {
            auto& view=viewport(List::settings);const float top=104;
            view.bounds={x,top+title_bar_.height(),right,bottom+title_bar_.height()};
            view.maximum=std::max(0.f,366.f-(bottom-top))/row_height;view.offset=std::clamp(view.offset,0.0,view.maximum);
            const float edge=right-(view.maximum>0?18.f:0.f);
            panel("wizard.connection",{x,top,edge,bottom},SurfaceVisual::transparent);
            auto& host=model_.ui.surfaces.back();host.parent="root";host.scroll=float(view.offset)*row_height;
            const auto first=model_.ui.widgets.size();connection_fields(x+16,edge-16,top,"wizard.connection");
            for (std::size_t i=first;i<model_.ui.widgets.size();++i) {auto& r=model_.ui.widgets[i].bounds;r.left-=x;r.right-=x;r.top-=top+title_bar_.height();r.bottom-=top+title_bar_.height();}
            if (view.maximum>0) {
                auto& bar=ScrollBar({.label=L"滚动连接设置",.maximum=view.maximum,.value=view.offset,.viewport=(bottom-top)/row_height,.length=bottom-top}).append(model_,"root",view.key);
                bar.area=WidgetArea::absolute;bar.bounds={right-16,view.bounds.top,right,view.bounds.bottom};
            }
        } else if (wizard_step_==1) {
            label(L"打开账号卡片，启用至少一个模型；任务将自动按负载分配。",x,107,width,13,"root",ColorToken::text_secondary);
            pools_section(x,141,right,bottom);
        } else if (wizard_step_==2) {
            panel("wizard.queue",{x,112,right,std::min(bottom,330.f)});
            field("newQueueName",L"为任务创建一个队列",x+20,131,width-156,"wizard.queue");
            button("create_queue",L"创建",right-120,155,100,true,true,"wizard.queue");
            queue_picker(x+20,208,width-40,"wizard.queue");
            label(L"每个队列独立保存任务和执行结果。",x+20,279,width-40,13,"wizard.queue",ColorToken::text_secondary);
        } else {
            panel("wizard.start",{x,112,right,std::min(bottom,365.f)});
            label(L"准备就绪",x+24,134,width-48,23,"wizard.start",ColorToken::text_primary,true);
            label(L"1. 复制主代理提示词，粘贴到主代理会话。",x+24,185,width-48,14,"wizard.start");
            label(L"2. 描述需求，主代理先判断是否值得并行。",x+24,221,width-48,14,"wizard.start");
            button("wizard.copy",wizard_copied_?L"已复制 · 再次复制":L"复制主代理提示词",x+24,278,174,true,!current_queue_.empty(),"wizard.start");
        }
        button("wizard.dismiss",L"稍后设置",x,h-58,100);
        if (wizard_step_>0) button("wizard.back",L"上一步",right-216,h-58,96);
        bool can_next=wizard_step_==0?(!settings_.value("authPath","").empty() || !settings_.value("configPath","").empty()):wizard_step_==1?
            std::ranges::any_of(settings_.at("pools"),[](const Json& p){return p.value("enabled",false);}):wizard_step_==2?
            std::ranges::any_of(queues_,[&](const Json& q){return q.at("queueId")==current_queue_ && !q.value("legacy",false);}):wizard_copied_;
        button("wizard.next",wizard_step_==3?L"完成":L"下一步",right-108,h-58,108,true,can_next);
    }
    void redraw() {
        if (!window) return;
        RECT rect{};
        GetClientRect(window,&rect);
        const DpiScale scale(GetDpiForWindow(window));
        build_view(float(scale.dips(rect.right)),float(scale.dips(rect.bottom)),IsZoomed(window)!=FALSE);
        InvalidateRect(window,nullptr,FALSE);
    }
    void build_view(float w,float client_height,bool maximized) {
        if (w < 100 || client_height < 100) return;
        const auto* focus=widget(model_,model_.focused);
        const auto focus_key=focus?focus->key:std::string{};
        const auto* hover=widget(model_,model_.hovered);
        const auto hover_key=hover?hover->key:std::string{};
        const auto* pressed=widget(model_,model_.pressed);
        const auto pressed_key=pressed?pressed->key:std::string{};
        title_bar_.configure({
            .title=L"肥鱼重工", .minimize_label=L"最小化",
            .maximize_label=maximized?L"还原":L"最大化", .close_label=L"关闭",
            .maximized=maximized, .pane_toggle=true, .pane_toggle_label=L"切换导航栏",
        });
        const float h = client_height-title_bar_.height();
        layout_=WidgetLayout(w,client_height);
        model_.ui.widgets.clear();
        model_.ui.surfaces.clear();
        for (auto& view:viewports_) view.bounds={};
        panel("root",{0,0,w,client_height},SurfaceVisual::transparent);
        title_bar_.append(model_,w);
        if (logo_ && logo_->status()==ImageStatus::ready) {
            const auto icon=std::ranges::find(model_.ui.widgets,"titlebar.icon",&Widget::key);
            if (icon!=model_.ui.widgets.end()) {
                icon->bounds={icon->bounds.left-2,icon->bounds.top-2,icon->bounds.right+2,icon->bounds.bottom+2};
                Image({.source=logo_,.width=20,.height=20,.description=L"肥鱼重工"}).apply(*icon);
            }
        }
        const auto selected_page=page_=="queues"?"queues":page_=="onboarding"?"connection":page_=="pools" ? "pools" :
            page_=="connection" ? "connection" : "sessions";
        NavigationViewOptions navigation;
        navigation.id="sidebar";
        navigation.pane_expanded=navigation_open_ && w>=minimum_width;
        navigation.selected_id=selected_page;
        navigation.items={{"sessions",L"会话",L"\uE8BD",!busy_,{}},
                          {"pools",L"账号与模型池",L"\uE716",!busy_,{}},
                          {"queues",L"队列管理",L"\uE8F1",!busy_,{}}};
        navigation.settings={"connection",L"设置",L"\uE713",!busy_,{}};
        navigation.expanded_width=w<900?166.f:196.f;
        navigation.pane_toggle_visible=false;
        navigation.search_visible=false;
        // The pane keeps the window material visible, like a WinUI app; every
        // opaque path still paints the ordinary pane fill.
        navigation.backdrop_layer=backdrop_active_;
        navigation_.configure(std::move(navigation));
        navigation_.append(model_,w,client_height,title_bar_.height());
        const float inset=w<900?18.f:26.f;
        const float content=w-navigation_.width()-2*inset;
        const float width=std::min(content,1440.f), x=navigation_.width()+inset+(content-width)/2, right=x+width;
        const std::map<std::string,std::wstring> names{{"sessions",L"会话"},{"pools",L"账号与模型池"},
            {"connection",L"设置"},{"queues",L"队列管理"},{"onboarding",L"开始使用"},{"detail",L"会话详情"}};
        auto& mcp_status=add("copy_mcp",WidgetKind::button,L"",std::max(210.f,w-438),-title_bar_.height(),280,32,"titlebar.titlebar");
        Button({.text=http_?L"MCP · "+widen(http_->url()).substr(7):L"MCP · stdio",.width=280}).apply(mcp_status);
        label(names.at(page_),x,19,width-166,25);

        if (page_=="sessions") {
            session_page(x,right,h);
        } else if (page_=="connection") {
            connection_page(x,right,h);
        } else if (page_=="queues") {
            queues_page(x,right,h);
        } else if (page_=="onboarding") {
            onboarding_page(x,right,h);
        } else if (page_=="pools") {
            pools_page(x,right,h);
        } else if (page_=="detail" && selected_.is_object()) {
            button("nav.sessions",L"返回会话",right-110,20,110);
            const float left=x+16, inner=width-32;
            panel("session_detail",{x,64,right,219});
            label(title(selected_,"title"),left,76,inner,19,"session_detail",ColorToken::text_primary,true);
            const auto batch=title(selected_,"batch"), version=title(selected_,"resultVersion");
            label(status(selected_)+(selected_.value("stale",false)?L"（登记或上次状态）":L"")+
                (batch.empty()?L"":L"  ·  批次 "+batch)+(version.empty()?L"":L"  ·  结果版本 "+version),
                left,107,inner,13,"session_detail",status_color(selected_));
            label(L"工作区  "+title(selected_,"workspace"),left,132,inner,13,"session_detail",ColorToken::text_secondary);
            const auto model_name=title(selected_,"model"),effort=title(selected_,"effort");
            label(L"账号  "+session_account(selected_)+L"    模型  "+(model_name.empty()?L"—":model_name)+
                L"    推理强度  "+(effort.empty()?L"—":effort),left,152,inner,13,"session_detail",ColorToken::text_secondary);
            const bool linked=selected_.contains("dshId");
            const bool receipt=!selected_.value("resultVersion","").empty();
            const bool legacy=selected_.value("readOnly",false);
            button("refresh_row",L"刷新状态",left,174,92,false,linked,"session_detail");
            button("read_row",result_loading_?L"正在读取…":L"重新读取",left+102,174,92,false,can_read_result()&&!result_loading_,"session_detail");
            if (legacy) {
                label(L"来自 Codex · 请在原插件中确认或取消",left+208,181,inner-208,12,"session_detail",ColorToken::text_secondary);
            } else {
                button("cancel_row",L"取消",left+204,174,72,false,linked&&!receipt,"session_detail");
                button("mark_done",L"确认处理",left+286,174,104,true,receipt&&can_read_result()&&!selected_.value("processed",false),"session_detail");
                button("mark_failed",L"标记为失败",left+398,174,104,false,linked&&!receipt,"session_detail");
            }
            float result_top=231;
            const auto failure=can_read_result()?failure_text():std::wstring{};
            if (!failure.empty()) {
                const auto height=std::clamp((h-result_top)*.33f,105.f,171.f);
                panel("failure",{x,result_top,right,result_top+height});
                label(L"失败原因",left,result_top+11,inner,17,"failure",ColorToken::status_error,true);
                button("copy_failure",L"复制原因",right-104,result_top+6,88,false,true,"failure");
                auto& box=add("failure_text",WidgetKind::textbox,L"",left,result_top+42,inner,height-52,"failure");
                TextBox(TextBoxOptions{.text=fatfish::result_preview(failure),.read_only=true,.multiline=true,.height=height-52}).apply(box);
                result_top+=height+12;
            }
            panel("result",{x,result_top,right,h-30});
            label(detail_from_history_?L"结果 · DSH 本机历史":L"结果",left,result_top+11,inner,17,"result",ColorToken::text_primary,true);
            if (!output_.empty()) button("copy_result",L"复制结果",right-104,result_top+6,88,false,true,"result");
            const auto text=output_.empty() && !detail_read_error_.empty()?L"结果读取失败\r\n"+detail_read_error_:output_;
            if (!text.empty()) {
                const float height=std::max(35.f,h-result_top-87);
                auto& box=add("output",WidgetKind::textbox,L"",left,result_top+42,inner,height,"result");
                TextBox(TextBoxOptions{.text=fatfish::result_preview(text),.read_only=true,.multiline=true,.height=height}).apply(box);
            } else label(!can_read_result() && selected_.contains("reviewState")?L"对抗审查通过后可查看开发结果":
                result_loading_?L"正在读取结果…":result_loaded_?L"当前结果没有可显示的文本":L"尚无可读取的结果",
                left,result_top+47,inner,13,"result",ColorToken::text_secondary);
        }
        notice_toast(x,right,h);
        if (window) {
            if (!notice_.empty() && notice_!=notice_armed_) {
                KillTimer(window,notice_timer);
                SetTimer(window,notice_timer,4500,nullptr);
                notice_armed_=notice_;
            } else if (notice_.empty() && !notice_armed_.empty()) {
                KillTimer(window,notice_timer);
                notice_armed_.clear();
            }
        }
        if (pending_dialog_) {
            auto options=std::exchange(pending_dialog_,std::nullopt);
            dialog_.configure(std::move(*options));
            WidgetLayout provisional(w,client_height);
            append_widget_layout(provisional,model_);
            if (!dialog_.open(model_,provisional,{})) notice_=L"对话框暂时无法打开，请重试";
        } else if (dialog_.is_open()) {
            try { dialog_.compose(model_); }
            catch (const std::exception& error) { fatfish::diagnostics::caught(); notice_=widen(error.what()); }
        }
        append_widget_layout(layout_,model_);
        if (model_.focused<choice_base) model_.focused=control_id(focus_key);
        if (model_.hovered<choice_base) model_.hovered=control_id(hover_key);
        if (model_.pressed<choice_base) model_.pressed=control_id(pressed_key);
    }
    Json paths() const {
        const auto& auth=fields_.at("authPath");
        const auto& config=fields_.at("configPath");
        const bool automatic=(!config.empty() && auth.empty()) || (automatic_auth_ && auth==detected_auth_);
        return {{"configPath",narrow(config)},{"authPath",narrow(auth)},{"automaticAuth",automatic}};
    }
    Json dsh_profile_input() const {
        auto input=paths();
        input.update(Json{{"revision",settings_.at("revision")},{"profileId",draft_dsh_profile_},
            {"dshName",narrow(fields_.at("dshName"))},{"permission","danger-full-access"},
            {"preset","ptc"}});
        return input;
    }
    void test_dsh_connection() {
        job([cluster=cluster_,input=paths()] {
            try { return cluster.invoke("cluster_test_dsh_connection",input); }
            catch (const std::exception& error) { fatfish::diagnostics::caught(); return Json{{"error",error.what()}}; }
        },[this](Json value) {
            const bool failed=value.contains("error");
            std::wstring message;
            if (failed) message=title(value,"error");
            else {
                message=L"实时目录包含 "+std::to_wstring(value.value("accounts",0))+L" 个账号和 "+
                    std::to_wstring(value.value("models",0))+L" 个模型。";
                const auto failures=value.value("failedProviders",0);
                if (failures) message+=L"\n"+std::to_wstring(failures)+L" 个提供方的模型目录查询失败，请在 DSH 中检查配置。";
            }
            notice_=message;
            notice_severity_=failed?InfoBarSeverity::error:InfoBarSeverity::success;
            tell(failed?L"DSH 连接失败":L"DSH 连接成功",message);
        });
    }
    void check_dsh_version() {
        job([cluster=cluster_,input=paths()] {
            try { return cluster.invoke("cluster_check_dsh_version",input); }
            catch (const std::exception& error) { fatfish::diagnostics::caught(); return Json{{"error",error.what()}}; }
        },[this](Json value) {
            if (value.contains("error")) {
                const auto message=title(value,"error");
                notice_=message;
                notice_severity_=InfoBarSeverity::error;
                tell(L"无法检测 DSH 版本",message);
                return;
            }
            const bool supported=value.at("supported").get<bool>();
            notice_=L"当前 DSH 版本 "+title(value,"version");
            auto message=notice_+L"\n支持的 DSH 版本 "+widen(fatfish::supported_dsh_version);
            if (!supported) message+=L"\n\n版本不匹配。请将肥鱼重工和 DSH 都升级到最新版，然后重新检测。";
            notice_severity_=supported?InfoBarSeverity::success:InfoBarSeverity::warning;
            tell(supported?L"DSH 版本匹配":L"DSH 版本不匹配",message);
        });
    }
    void commit_concurrency() {
        const auto* box=widget(model_,model_.focused);
        if (!box || !box->binding.starts_with("schedule.concurrency.")) return;
        const auto action=box->binding;
        const auto draft=fields_.find(action);
        if (draft==fields_.end()) return;
        std::size_t length=0;
        int value=0;
        try {value=std::stoi(draft->second,&length);}
        catch (const std::exception&) { fatfish::diagnostics::caught();}
        if (value<1 || value>1000 || length!=draft->second.size()) {
            fields_.erase(draft);
            notice_=L"并发必须是 1 至 1000 的整数，已恢复上次保存的值";
            redraw();
            return;
        }
        save_schedule(action,value);
    }
    void save_schedule(std::string action,Json value) {
        if (busy_) return;
        fields_.erase(action);
        try {
            constexpr auto prefix=std::string_view("schedule.").size();
            const auto split=action.find('.',prefix);
            const auto field=action.substr(prefix,split-prefix);
            const auto id=action.substr(split+1);
            const auto expected=settings_.at("pools").at(id).at(field);
            settings_=cluster_.update_model_field(id,field,expected,value);
            update_pools();
            notice_=L"模型配置已保存";
            notice_severity_=InfoBarSeverity::success;
        } catch (const std::exception& error) { fatfish::diagnostics::caught();
            notice_=L"保存失败 · "+widen(error.what());
            try {settings_=cluster_.invoke("cluster_get_settings");update_pools();}
            catch (const std::exception&) { fatfish::diagnostics::caught();}
        }
        redraw();
    }
    void click(int control) {
        // The ContentDialog owns the whole input scope while it is open.
        if (dialog_.is_open()) {
            if (control<choice_base && dialog_.invoke(model_,control)) redraw();
            return;
        }
        if (control>=choice_base) {
            ComboBoxChange change;
            if (ComboBox::select(model_,static_cast<std::size_t>(control-choice_base),&change))
                combo_changed(change);
            return;
        }
        auto* w=widget(model_,control);
        if (!interactive(w)) return;
        if (w->kind==WidgetKind::tab && completed_tabs_.invoke(model_,control)) {
            redraw();
            return;
        }
        if (SettingsCard::is_card(*w) && SettingsCard::clickable(*w)) {
            const auto key=std::string_view(w->key);
            const auto section_of=[&](std::string_view prefix) {
                return std::string(key.substr(prefix.size(),key.size()-prefix.size()-std::string_view(".header").size()));
            };
            if (key.starts_with("account.") && key.ends_with(".header")) {
                const auto id=section_of("account.");
                if (!expanded_accounts_.erase(id)) expanded_accounts_.insert(id);
                redraw();
            } else if (key.starts_with("settings.") && key.ends_with(".header")) {
                const auto id=section_of("settings.");
                const bool expanding=!expanded_settings_.value(id,false);
                try {
                    expanded_settings_=cluster_.invoke("cluster_desktop_settings_expanders",
                        {{"section",id},{"expanded",expanding}});
                } catch (const std::exception& error) { fatfish::diagnostics::caught();
                    notice_=L"展开状态保存失败 · "+widen(error.what());
                    notice_severity_=InfoBarSeverity::error;
                }
                redraw();
            }
            return;
        }
        if (SettingsExpander::is_header(*w)) {
            const auto key=std::string_view(w->key);
            const auto section_id=[&](std::string_view prefix) {
                const auto start=prefix.size();
                const auto end=key.find('.',start);
                return std::string(key.substr(start,end==std::string_view::npos?key.size()-start:end-start));
            };
            if (key.starts_with("account.")) {
                const auto id=section_id("account.");
                if (!expanded_accounts_.erase(id)) expanded_accounts_.insert(id);
                redraw();
            } else if (key.starts_with("settings.")) {
                const auto id=section_id("settings.");
                if (id=="appearance" || id=="general" || id=="dsh") {
                    const bool expanding=!expanded_settings_.value(id,false);
                    try {
                        expanded_settings_=cluster_.invoke("cluster_desktop_settings_expanders",
                            {{"section",id},{"expanded",expanding}});
                    } catch (const std::exception& error) { fatfish::diagnostics::caught();
                        notice_=L"展开状态保存失败 · "+widen(error.what());
                    }
                }
                redraw();
            }
            return;
        }
        if (Segmented::is_segment(*w)) {
            const auto change=Segmented::pointer_down(model_,"pools.segment",Segmented::index(*w));
            if (change.changed) {
                enabled_models_only_=change.new_index==1;
                viewport(List::all_pools).offset=0;
            }
            redraw();
            return;
        }
        if (Expander::is_header(*w) && w->key.starts_with("expand.")) {
            const auto id=w->key.substr(7);if (!expanded_accounts_.erase(id)) expanded_accounts_.insert(id);redraw();return;
        }
        if (Expander::is_header(*w)) {
            std::string_view section=w->key;
            section.remove_prefix(std::string_view("settings.").size());
            section.remove_suffix(std::string_view(".header").size());
            const auto key=std::string(section);
            const bool expanding=!expanded_settings_.value(key,false);
            try {
                expanded_settings_=cluster_.invoke("cluster_desktop_settings_expanders",{{"section",key},{"expanded",expanding}});
            } catch (const std::exception& error) { fatfish::diagnostics::caught();
                notice_=L"展开状态保存失败 · "+widen(error.what());
            }
            redraw();
            return;
        }
        if (w->visual==WidgetVisual::toggle_switch || w->visual==WidgetVisual::check_box) {
            save_schedule(w->action,!w->selected);
            return;
        }
        if (w->kind==WidgetKind::select) {
            if (w->key=="queueId") {
                try { queues_=cluster_.invoke("cluster_find_queues").at("queues"); redraw(); }
                catch (const std::exception& error) { fatfish::diagnostics::caught(); notice_=widen(error.what()); redraw(); return; }
                control=control_id("queueId");
            }
            if (ComboBox::open(model_,control)) combo_changed({});
            return;
        }
        if (w->kind!=WidgetKind::button) return;
        // The notice toast close button carries its identity on the InfoBar key.
        if (w->key=="notice.toast.close" || (w->surface=="notice.toast" && w->key.ends_with(".close"))) {
            notice_.clear();
            notice_armed_.clear();
            KillTimer(window,notice_timer);
            redraw();
            return;
        }
        if (w->key=="window.minimize") { ShowWindow(window,SW_MINIMIZE); return; }
        if (w->key=="window.maximize") { ShowWindow(window,IsZoomed(window)?SW_RESTORE:SW_MAXIMIZE); return; }
        if (w->key=="window.close") { PostMessageW(window,WM_CLOSE,0,0); return; }
        if (w->key=="titlebar.pane-toggle") { navigation_open_=!navigation_open_; redraw(); return; }
        if (busy_) return;
        if (auto page=navigation_.item_id(w->key); !page.empty()) { nav(std::move(page)); return; }
        // Library components set the identity on the key; host widgets also set
        // the action. Read whichever carries this control's command.
        const auto name=!w->action.empty()?w->action:w->key;
        try {
            if (name=="notice.toast.close") {
                notice_.clear();
                notice_armed_.clear();
                KillTimer(window,notice_timer);
                redraw();
                return;
            }
            if (name.starts_with("nav.")) {nav(name.substr(4));return;}
            if (name.starts_with("expand.")) {
                const auto id=name.substr(7);
                if (!expanded_accounts_.erase(id)) expanded_accounts_.insert(id);
                redraw();
                return;
            }
            if (name=="copy_mcp") {notice_=copy_text(http_?widen(http_->url()):L"FatFishBox.exe --mcp")?L"已复制 MCP 地址":L"剪贴板暂不可用";redraw();return;}
            if (name=="pools.clear") {
                ask(L"清空账号与模型池",
                    L"这会删除本机保存的全部账号和模型配置。DSH 中的配置不受影响，之后可以重新导入。",
                    L"清空",[this] {
                        job([this] { return cluster_.invoke("cluster_desktop_pools",{{"action","clear"}}); },
                            [this](Json value) { apply_pools(value); notice_=L"已清空账号与模型池"; });
                    });
                return;
            }
            if (name=="pools.prune") {
                ask(L"清理已下架模型",L"只删除 DSH 最近一次导入的目录里已经没有的模型；正在被任务使用的会保留。",
                    L"清理",[this] {
                        job([this] { return cluster_.invoke("cluster_desktop_pools",{{"action","prune_missing"}}); },
                            [this](Json value) {
                                const auto removed=value.value("removed",0);
                                apply_pools(value);
                                notice_=removed?L"已清理 "+std::to_wstring(removed)+L" 个已下架模型":L"没有需要清理的模型";
                            });
                    });
                return;
            }
            if (name=="pools.expand") {
                const bool all=account_models_.empty() || std::ranges::all_of(account_models_,
                    [&](const auto& entry) {return expanded_accounts_.contains(entry.first);});
                if (all) expanded_accounts_.clear();
                else for (const auto& [id,models]:account_models_) expanded_accounts_.insert(id);
                redraw();
                return;
            }
            if (name.starts_with("account.delete.")) {
                const auto id=name.substr(std::string_view("account.delete.").size());
                const auto name_of=account_models_.contains(id) && settings_.at("accounts").contains(id)?
                    title(settings_.at("accounts").at(id),"name"):widen(id);
                const auto count=account_models_.contains(id)?account_models_.at(id).size():std::size_t{};
                ask(L"删除账号 "+name_of,
                    L"将同时删除这个账号下的 "+std::to_wstring(count)+L" 个模型配置。正在被任务使用的账号无法删除。",
                    L"删除",[this,id] {
                        job([this,id] { return cluster_.invoke("cluster_desktop_pools",
                                {{"action","delete_account"},{"accountId",id}}); },
                            [this](Json value) { apply_pools(value); notice_=L"账号已删除"; });
                    });
                return;
            }
            if (name.starts_with("pool.delete.")) {
                const auto id=name.substr(std::string_view("pool.delete.").size());
                ask(L"删除模型",L"只删除本机的模型配置，不会影响 DSH 中的模型。正在被任务使用的模型无法删除。",
                    L"删除",[this,id] {
                        job([this,id] { return cluster_.invoke("cluster_desktop_pools",
                                {{"action","delete_pool"},{"poolId",id}}); },
                            [this](Json value) { apply_pools(value); notice_=L"模型已删除"; });
                    });
                return;
            }
            if (name.starts_with("account.rename.")) {
                const auto id=name.substr(std::string_view("account.rename.").size());
                const auto key="accountName."+id;
                const auto value=narrow(fields_[key]);
                if (value.empty()) {notice_=L"账号名称不能为空";redraw();return;}
                job([this,id,value] { return cluster_.invoke("cluster_desktop_pools",
                        {{"action","rename_account"},{"accountId",id},{"name",value}}); },
                    [this](Json value) { apply_pools(value); notice_=L"账号名称已保存"; });
                return;
            }
            if (name.starts_with("account.add.")) {
                const auto id=name.substr(std::string_view("account.add.").size());
                const auto key="newModel."+id;
                const auto value=narrow(fields_[key]);
                if (value.empty()) {notice_=L"请填写模型 ID";redraw();return;}
                job([this,id,value] { return cluster_.invoke("cluster_desktop_pools",
                        {{"action","add_pool"},{"accountId",id},{"model",value},{"name",value}}); },
                    [this,key](Json result) { fields_[key].clear(); apply_pools(result); notice_=L"已添加模型，可在卡片里启用"; });
                return;
            }
            if (name=="pools.filter") {enabled_models_only_=!enabled_models_only_;viewport(List::all_pools).offset=0;redraw();return;}
            if (name=="wizard.back") {wizard_step_=std::max(0,wizard_step_-1);viewport(List::all_pools).offset=0;viewport(List::settings).offset=0;redraw();return;}
            if (name=="wizard.copy") {wizard_copied_=copy_agent_setup();redraw();return;}
            if (name=="wizard.dismiss") {cluster_.invoke("cluster_desktop_onboarding",{{"dismissed",true}});nav("sessions");return;}
            if (name=="wizard.next") {
                if (wizard_step_==3) {cluster_.invoke("cluster_desktop_onboarding",{{"completed",true},{"dismissed",false}});nav("sessions");}
                else {++wizard_step_;viewport(List::all_pools).offset=0;redraw();}return;
            }
            if (name=="copy_agent_setup") {copy_agent_setup();return;}
            if (name=="copy_team_setup") {copy_team_setup();return;}
            if (name=="sessions.active" || name=="sessions.completed") {compact_completed_=name=="sessions.completed";redraw();return;}
            if (name=="save_team") {
                Json input={{"revision",team_settings_.at("revision")}};
                const auto value=fields_["team.totalConcurrency"];std::size_t end=0;const auto count=std::stoi(value,&end);
                if (end!=value.size()) throw std::runtime_error("最大并发须为2–64的整数");input["totalConcurrency"]=count;
                call("team_update_settings",input,[this](Json value){team_settings_=std::move(value);notice_=L"最大并发已保存，在途任务继续运行";});return;
            }
            if (name=="create_queue") {
                call("cluster_create_queue",{{"name",narrow(fields_["newQueueName"])},{"requestId",fatfish::id()}},[this](Json queue) {
                    fields_["newQueueName"].clear();
                    switch_queue(queue.at("queueId").get<std::string>());
                    notice_=L"已创建并切换到新队列";
                });
                return;
            }
            if (name=="delete_queue") {
                const auto queue_id=current_queue_;
                const auto queue=std::ranges::find_if(queues_,[&](const Json& row){return row.at("queueId")==queue_id;});
                if (queue==queues_.end() || queue->value("legacy",false)) return;
                ask(L"删除队列「"+title(*queue,"name")+L"」",
                    L"删除后，此队列将从列表中移除，Agent 无法再领取该队列的交接。会话、回执和返修记录仍保存在本机，已派发的 DSH 会话会继续运行。",
                    L"删除队列",[this,queue_id] {
                        job([this,queue_id] {
                            cluster_.delete_desktop_queue(queue_id);
                            return cluster_.invoke("cluster_desktop_queue");
                        },[this](Json selection) {
                            switch_queue(selection.at("queueId").get<std::string>());
                            notice_=L"队列已删除";
                            notice_severity_=InfoBarSeverity::success;
                        });
                    });
                return;
            }
            if (name=="rename_queue") {
                call("cluster_rename_queue",{{"queueId",current_queue_},{"name",narrow(fields_["queueName"])}},[this](Json) {
                    fields_["queueName"].clear();
                    local_snapshot();
                    notice_=L"已重命名当前队列";
                });
                return;
            }
            if (name=="copy_result") {
                notice_=copy_text(output_)?L"已复制结果":L"剪贴板暂不可用";
                redraw();return;
            }
            if (name=="copy_failure") {
                notice_=copy_text(failure_text())?L"已复制失败原因":L"剪贴板暂不可用";
                redraw();return;
            }
            if (name.starts_with("raise.") || name.starts_with("lower.")) {
                const auto id=name.substr(6);
                save_schedule("schedule.concurrency."+id,
                    settings_.at("pools").at(id).at("concurrency").get<int>()+(name.starts_with("raise.")?1:-1));
                return;
            }
            if (name.starts_with("row.")) {
                selected_=visible_sessions_.at(std::stoul(name.substr(4)));
                nav("detail");
                read_detail_result();
                return;
            }
            if (name=="read_row") {read_detail_result();return;}
            if (name=="mark_failed") {
                const auto key=selected_.at("id").get<std::string>();
                job([this,key] {return cluster_.for_queue(current_queue_).mark_desktop_failed(key);},[this](Json) {
                    local_snapshot();
                    notice_=L"已标记为失败，会话已进入待处理";
                    notice_severity_=InfoBarSeverity::success;
                });
                return;
            }
            if (name=="detect_dsh") {
                detect_dsh_profiles();
            } else if (name=="authorize_dsh_desktop") {
                authorize_desktop();
            } else if (name=="test_dsh") {
                test_dsh_connection();
            } else if (name=="check_dsh_version") {
                check_dsh_version();
            } else if (name=="import") {
                call("cluster_import_models",(page_=="connection" || page_=="onboarding")?dsh_profile_input():Json::object(),[this](Json value) {
                    std::erase_if(fields_,[](const auto& entry){return entry.first.starts_with("schedule.");});
                    const bool onboarding=page_=="onboarding";local_snapshot();if (onboarding) {wizard_step_=1;redraw();} else nav("pools");notice_=L"已导入 "+std::to_wstring(value.value("accounts",0))+L" 个账号、"+std::to_wstring(value.value("models",0))+L" 个模型";
                    if (const auto configured=value.value("configuredModels",0);configured)
                        notice_+=L" · "+std::to_wstring(configured)+L" 个模型等待 DSH 确认可用";
                    if (const auto failures=value.value("failedProviders",0);failures)
                        notice_+=L" · "+std::to_wstring(failures)+L" 个提供方目录查询失败";
                    if (value.value("configurationUnavailable",false)) notice_+=L" · 未能读取 DSH 模型配置";
                });
            } else if (name=="save_connection") {
                call("cluster_save_dsh_profile",dsh_profile_input(),[this](Json value) {
                    settings_=std::move(value);
                    local_snapshot();
                    load_connection(L"已保存并启用所选 DSH 连接");
                });
            } else if (name.ends_with("_row") || name.starts_with("mark_")) {
                const std::map<std::string,std::string> operations{{"refresh_row","cluster_refresh_session"},{"cancel_row","cluster_cancel_session"},
                    {"mark_done","cluster_mark_receipt"}};
                Json input{{"sessionId",selected_.at("id")}};
                if (name.starts_with("mark_")) input.update(Json{{"resultVersion",selected_.at("resultVersion")},{"processed",name=="mark_done"}});
                call(operations.at(name),input,[this,name](Json value) {
                    const bool changed=value.at("resultVersion")!=selected_.at("resultVersion") || value.at("status")!=selected_.at("status");
                    selected_=std::move(value);local_snapshot();
                    if (changed || name=="refresh_row") read_detail_result();
                });
            }
        } catch (const std::exception& error) { fatfish::diagnostics::caught();notice_=widen(error.what());redraw();}
    }
};

LRESULT dispatch_window_impl(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app=reinterpret_cast<App*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if (msg==WM_NCCREATE) {
        app=static_cast<App*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        app->window=hwnd;
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(app));
    }
    if (!app) return DefWindowProcW(hwnd,msg,wp,lp);
    if (app->taskbar_recreated(msg)) return 0;
    switch (msg) {
    case WM_CREATE: app->init();return 0;
    case WM_SIZE: app->size(LOWORD(lp),HIWORD(lp));return 0;
    case WM_ACTIVATE: app->activate(LOWORD(wp)!=WA_INACTIVE);break;
    case WM_NCCALCSIZE:
        if (wp) {
            if (IsZoomed(hwnd)) {
                auto& bounds=reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0];
                MONITORINFO monitor{sizeof(monitor)};
                if (GetMonitorInfoW(MonitorFromRect(&bounds,MONITOR_DEFAULTTONEAREST),&monitor))
                    bounds=monitor.rcWork;
            }
            return 0;
        }
        break;
    case WM_NCHITTEST: {
        POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd,&point);
        const bool control=app->caption_control(point);
        if (!IsZoomed(hwnd)) {
            RECT client{};
            GetClientRect(hwnd,&client);
            const UINT dpi=GetDpiForWindow(hwnd);
            const int border=GetSystemMetricsForDpi(SM_CXSIZEFRAME,dpi)+GetSystemMetricsForDpi(SM_CXPADDEDBORDER,dpi);
            const bool left=point.x<border, right=point.x>=client.right-border;
            const bool top=point.y<border, bottom=point.y>=client.bottom-border;
            if (bottom) return left?HTBOTTOMLEFT:right?HTBOTTOMRIGHT:HTBOTTOM;
            if (!control) {
                if (top) return left?HTTOPLEFT:right?HTTOPRIGHT:HTTOP;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
            }
        }
        return !control && app->in_caption(point)?HTCAPTION:HTCLIENT;
    }
    case WM_SETTINGCHANGE: app->settings_changed();break;
    case WM_DPICHANGED: {
        auto* bounds=reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd,nullptr,bounds->left,bounds->top,bounds->right-bounds->left,bounds->bottom-bounds->top,SWP_NOACTIVATE|SWP_NOZORDER);
        app->dpi(HIWORD(wp));return 0;
    }
    case WM_GETMINMAXINFO: {
        DefWindowProcW(hwnd,msg,wp,lp);
        auto* info=reinterpret_cast<MINMAXINFO*>(lp);
        const auto scale=GetDpiForWindow(hwnd);
        info->ptMinTrackSize={MulDiv(minimum_width,scale,96),MulDiv(minimum_height,scale,96)};
        MONITORINFO monitor{sizeof(monitor)};
        if (GetMonitorInfoW(MonitorFromWindow(hwnd,MONITOR_DEFAULTTONEAREST),&monitor)) {
            info->ptMaxPosition={monitor.rcWork.left-monitor.rcMonitor.left,monitor.rcWork.top-monitor.rcMonitor.top};
            info->ptMaxSize={monitor.rcWork.right-monitor.rcWork.left,monitor.rcWork.bottom-monitor.rcWork.top};
        }
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT state{};BeginPaint(hwnd,&state);app->paint();EndPaint(hwnd,&state);return 0;
    }
    case WM_MOUSEMOVE: app->hover(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));return 0;
    case WM_MOUSELEAVE: app->leave();return 0;
    case WM_MOUSEWHEEL: {
        POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd,&point);
        app->wheel(point.x,point.y,GET_WHEEL_DELTA_WPARAM(wp));return 0;
    }
    case WM_LBUTTONDOWN: app->down(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));return 0;
    case WM_LBUTTONDBLCLK: app->down(GET_X_LPARAM(lp),GET_Y_LPARAM(lp),true);return 0;
    case WM_LBUTTONUP: app->up(GET_X_LPARAM(lp),GET_Y_LPARAM(lp));return 0;
    case WM_CAPTURECHANGED: app->lost_capture();return 0;
    case WM_KEYDOWN: if (app->key(wp)) return 0;break;
    case WM_KEYUP: app->key_up(wp);break;
    case WM_SYSKEYDOWN: if ((wp==VK_UP || wp==VK_DOWN) && app->key(wp)) return 0;break;
    case WM_CHAR: app->type(static_cast<wchar_t>(wp));return 0;
    case finished: app->receive();return 0;
    case usage_finished: app->receive_usage();return 0;
    case sessions_finished: app->receive_sessions();return 0;
    case detail_finished: app->receive_detail_result();return 0;
    case dialog_action: app->run_pending_action();return 0;
    case WM_TIMER:
        if (wp==notice_timer) { app->expire_notice();return 0; }
        if (wp==usage_timer) { app->sync_usage();return 0; }
        if (wp==sessions_timer) { app->refresh_sessions_automatically();return 0; }
        break;
    case tray_notification: app->tray_event(wp,lp);return 0;
    case WM_CLOSE: app->closing();return 0;
    case WM_DESTROY: app->remove_tray_icon();PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

LRESULT CALLBACK dispatch_window(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) noexcept {
    try { return dispatch_window_impl(hwnd,msg,wp,lp); }
    catch (...) {
        fatfish::diagnostics::caught();
        if (msg==WM_PAINT) ValidateRect(hwnd,nullptr);
        if (msg==WM_CREATE) return -1;
        if (msg==WM_NCCREATE) return FALSE;
        // Avoid recursive error dialogs from paint/timer failures.
        static DWORD last_notice=0;
        const DWORD tick=GetTickCount();
        if (!last_notice || tick-last_notice>30000) {
            last_notice=tick;
            MessageBoxW(hwnd,L"操作发生异常，已记录到程序旁的 logs 文件夹。请重试；若持续出现，请重启程序并查看日志。",L"肥鱼重工 · 操作异常",MB_OK|MB_ICONERROR);
        }
        return 0;
    }
}

int render_offscreen(std::vector<std::wstring> arguments) {
    const auto initialized=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    int result=0;
    try {
        if (arguments.size()!=2 && arguments.size()!=5 && arguments.size()!=6)
            throw std::runtime_error("用法：--render-offscreen <settings|sessions|pools|queues|onboarding> <output.png> [width height dpi [light|dark]]");
        const auto page=narrow(arguments[0]);
        if (page!="settings" && page!="sessions" && page!="pools" && page!="queues" && page!="onboarding" && page!="onboarding-models" && page!="onboarding-queue" && page!="onboarding-start") throw std::runtime_error("未知离屏页面");
        const auto number=[&](std::size_t index,UINT maximum) {
            const auto& value=arguments[index];
            std::size_t end{};
            const auto parsed=std::stoul(value,&end);
            if (end!=value.size() || parsed==0 || parsed>maximum) throw std::runtime_error("离屏尺寸或 DPI 无效");
            return static_cast<UINT>(parsed);
        };
        const auto width=arguments.size()>=5?number(2,8192):1100;
        const auto height=arguments.size()>=5?number(3,8192):720;
        const auto dpi=arguments.size()>=5?number(4,768):96;
        std::string theme;
        if (arguments.size()==6) {
            const auto& value=arguments[5];
            if (value==L"light" || value==L"dark" || value==L"system") theme=narrow(value);
            else throw std::runtime_error("未知离屏主题");
        }
        if (width*96<minimum_width*dpi || height*96<minimum_height*dpi)
            throw std::runtime_error("离屏尺寸小于窗口最小尺寸");
        if (FAILED(initialized)) throw std::runtime_error("离屏渲染 COM 初始化失败");
        App app;
        app.render_offscreen(page,arguments[1],width,height,dpi,theme);
    } catch (const std::exception& error) { fatfish::diagnostics::caught();
        fatfish::mcp_diagnostic(error.what());
        result=1;
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return result;
}
}

int WINAPI application_main(HINSTANCE instance, int show) {
    int argc{};
    if (auto** argv=CommandLineToArgvW(GetCommandLineW(),&argc)) {
        const std::wstring mode=argc>=2?argv[1]:L"";
        if (mode==L"--render-offscreen") {
            std::vector<std::wstring> arguments(argv+2,argv+argc);
            LocalFree(argv);
            return render_offscreen(std::move(arguments));
        }
        if (mode==L"--team-call" && argc==4) {
            const fatfish::fs::path request=argv[2],response=argv[3];LocalFree(argv);
            try {
                const auto input=fatfish::read_json(request);
                const auto name=input.at("tool").get<std::string>();
                if (!name.starts_with("team_")) throw std::runtime_error("此入口只允许 team_* 工具");
                const auto result=Cluster().invoke_mcp(name,input.value("arguments",Json::object()));
                std::ofstream output(response,std::ios::binary);output<<Json{{"ok",true},{"result",result}}.dump();output.close();return output?0:1;
            } catch (const fatfish::DispatchError& e) {
                std::ofstream output(response,std::ios::binary);output<<Json{{"ok",false},{"error",e.what()},{"code",e.details.value("code",e.details.value("reason","team_request_failed"))},{"details",e.details}}.dump();return 1;
            } catch (const std::exception& e) {
                std::ofstream output(response,std::ios::binary);output<<Json{{"ok",false},{"error",e.what()},{"code","team_request_failed"}}.dump();return 1;
            }
        }
        LocalFree(argv);
        if (argc==2 && mode==L"--mcp") return fatfish::run_mcp_stdio();
        if (argc==2 && mode==L"--team-mcp") return fatfish::run_mcp_stdio(true);
        if (argc==2 && mode==L"--mcp-http") return fatfish::run_mcp_http();
    }
    const auto initialized=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
    try {
        App app;
        try { app.prepare(Cluster().invoke("cluster_desktop_appearance")); }
        catch (const std::exception&) { fatfish::diagnostics::caught(); app.prepare(Json::object()); }
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style=CS_DBLCLKS;
        wc.hInstance=instance;wc.lpfnWndProc=dispatch_window;wc.lpszClassName=L"FatFishBoxWindow";
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        wc.hIcon=static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(IDI_FATFISHBOX),IMAGE_ICON,
            GetSystemMetrics(SM_CXICON),GetSystemMetrics(SM_CYICON),LR_SHARED));
        wc.hIconSm=static_cast<HICON>(LoadImageW(instance,MAKEINTRESOURCEW(IDI_FATFISHBOX),IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON),GetSystemMetrics(SM_CYSMICON),LR_SHARED));
        if (!RegisterClassExW(&wc)) throw std::runtime_error("窗口类注册失败");
        const auto bounds=startup_bounds();
        const auto hwnd=CreateWindowExW(app.uses_transparent_surface()?WS_EX_NOREDIRECTIONBITMAP:0,wc.lpszClassName,L"肥鱼重工",WS_OVERLAPPEDWINDOW,
            bounds.left,bounds.top,bounds.left==CW_USEDEFAULT?bounds.right:bounds.right-bounds.left,
            bounds.top==CW_USEDEFAULT?bounds.bottom:bounds.bottom-bounds.top,nullptr,nullptr,instance,&app);
        if (!hwnd) throw std::runtime_error("窗口创建失败");
        SetWindowPos(hwnd,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
        ShowWindow(hwnd,show);
        MSG message{};
        BOOL status{};
        while ((status=GetMessageW(&message,nullptr,0,0))>0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (status==-1) throw std::runtime_error("Windows 消息读取失败");
    } catch (const std::exception& error) { fatfish::diagnostics::caught();
        MessageBoxW(nullptr,widen(error.what()).c_str(),L"肥鱼重工",MB_ICONERROR);
    }
    if (SUCCEEDED(initialized)) CoUninitialize();
    return 0;
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int show) {
    fatfish::diagnostics::initialize();
    try { return application_main(instance,show); }
    catch (...) {
        fatfish::diagnostics::caught();
        MessageBoxW(nullptr,L"程序启动失败，详细信息已记录到程序旁的 logs 文件夹。",L"肥鱼重工",MB_OK|MB_ICONERROR);
        return 1;
    }
}
