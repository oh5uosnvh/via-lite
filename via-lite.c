/* An independent, single-view browser shell for GTK 4 + WebKitGTK. */
#include <gtk/gtk.h>
#include <webkit/webkit.h>
#include <string.h>
#include <dlfcn.h>

/* WebKit's reference types use g_object_unref; its boxed pressure settings do not. */
/* Intentionally explicit: fail at first use if the distro ABI is incomplete. */
#define VIA_WEBKIT_API(X) \
    X(webkit_cookie_manager_set_persistent_storage) \
    X(webkit_get_major_version) \
    X(webkit_get_micro_version) \
    X(webkit_get_minor_version) \
    X(webkit_memory_pressure_settings_free) \
    X(webkit_memory_pressure_settings_new) \
    X(webkit_memory_pressure_settings_set_conservative_threshold) \
    X(webkit_memory_pressure_settings_set_kill_threshold) \
    X(webkit_memory_pressure_settings_set_memory_limit) \
    X(webkit_memory_pressure_settings_set_poll_interval) \
    X(webkit_memory_pressure_settings_set_strict_threshold) \
    X(webkit_navigation_action_get_request) \
    X(webkit_navigation_policy_decision_get_navigation_action) \
    X(webkit_navigation_policy_decision_get_type) \
    X(webkit_network_error_quark) \
    X(webkit_network_session_get_cookie_manager) \
    X(webkit_network_session_new) \
    X(webkit_network_session_new_ephemeral) \
    X(webkit_network_session_set_memory_pressure_settings) \
    X(webkit_policy_decision_ignore) \
    X(webkit_policy_error_quark) \
    X(webkit_response_policy_decision_get_type) \
    X(webkit_response_policy_decision_is_main_frame_main_resource) \
    X(webkit_response_policy_decision_is_mime_type_supported) \
    X(webkit_settings_set_auto_load_images) \
    X(webkit_settings_set_enable_webgl) \
    X(webkit_settings_set_hardware_acceleration_policy) \
    X(webkit_uri_request_get_uri) \
    X(webkit_web_context_get_type) \
    X(webkit_web_context_set_cache_model) \
    X(webkit_web_view_can_go_back) \
    X(webkit_web_view_can_go_forward) \
    X(webkit_web_view_get_back_forward_list) \
    X(webkit_web_view_get_settings) \
    X(webkit_web_view_get_title) \
    X(webkit_web_view_get_type) \
    X(webkit_web_view_get_uri) \
    X(webkit_web_view_go_back) \
    X(webkit_web_view_go_forward) \
    X(webkit_web_view_is_loading) \
    X(webkit_web_view_load_uri) \
    X(webkit_web_view_reload) \
    X(webkit_web_view_stop_loading)

static struct {
#define DECLARE(name) __typeof__(&name) name;
    VIA_WEBKIT_API(DECLARE)
#undef DECLARE
} wk;

static gboolean load_engine(void)
{
    static gboolean loaded;
    if (loaded) return TRUE;
    void *module = dlopen("libwebkitgtk-6.0.so.4", RTLD_NOW | RTLD_LOCAL);
    if (!module) {
        g_printerr("Unable to load WebKitGTK: %s\n", dlerror());
        return FALSE;
    }
#define RESOLVE(name) do { \
    wk.name = (__typeof__(wk.name))dlsym(module, #name); \
    if (!wk.name) { \
        g_printerr("WebKitGTK ABI is missing %s\n", #name); \
        dlclose(module); \
        return FALSE; \
    } \
} while (0);
    VIA_WEBKIT_API(RESOLVE)
#undef RESOLVE
#undef VIA_WEBKIT_API
    /* Registered GTypes need the shared object for the rest of this process. */
    loaded = TRUE;
    return TRUE;
}

/* Keep the WebKit public cast, type and error macros usable below. */
#define webkit_navigation_policy_decision_get_type wk.webkit_navigation_policy_decision_get_type
#define webkit_network_error_quark wk.webkit_network_error_quark
#define webkit_policy_error_quark wk.webkit_policy_error_quark
#define webkit_response_policy_decision_get_type wk.webkit_response_policy_decision_get_type
#define webkit_web_context_get_type wk.webkit_web_context_get_type
#define webkit_web_view_get_type wk.webkit_web_view_get_type

typedef WebKitMemoryPressureSettings PressureSettings;
G_DEFINE_AUTOPTR_CLEANUP_FUNC(PressureSettings, wk.webkit_memory_pressure_settings_free)

#define APP_NAME "Via Lite"
#define VERSION "0.1.0"
#define HOME_URI "about:blank"
#define MEMORY_PRESSURE_MIB 192

static gboolean software, private_mode, no_images;
static gchar **urls;

struct browser {
    GtkWindow *window;
    GtkEntry *address;
    GtkWidget *back, *forward, *reload;
    GtkLabel *notice;
    GtkBox *box;
    GtkWidget *empty;
    WebKitWebView *view;
};

static void open_uri(struct browser *b, const char *uri);

static const char *safe_uri(const char *uri)
{
    if (!uri) return NULL;
    if (g_str_equal(uri, HOME_URI)) return uri;
    const char *scheme = g_uri_peek_scheme(uri);
    if (!scheme || (g_ascii_strcasecmp(scheme, "http") &&
                    g_ascii_strcasecmp(scheme, "https"))) return NULL;
    g_autoptr(GUri) parsed = g_uri_parse(uri, G_URI_FLAGS_PARSE_RELAXED, NULL);
    if (!parsed || !g_uri_get_host(parsed) || !*g_uri_get_host(parsed) ||
        g_uri_get_userinfo(parsed)) return NULL;
    return uri;
}

static char *address_uri(const char *input)
{
    g_autofree char *text = g_strdup(input);
    g_strstrip(text);
    if (!*text) return g_strdup(HOME_URI);
    if (safe_uri(text)) return g_strdup(text);
    if (strstr(text, "://") || g_str_has_prefix(text, "about:") ||
        g_str_has_prefix(text, "file:") || g_str_has_prefix(text, "javascript:") ||
        g_str_has_prefix(text, "data:")) return NULL;
    if (!strpbrk(text, " \t\r\n")) {
        gsize authority_len = strcspn(text, "/?#");
        g_autofree char *authority = g_strndup(text, authority_len);
        if (strchr(authority, '.') || *authority == '[' ||
            g_str_equal(authority, "localhost") || g_str_has_prefix(authority, "localhost:")) {
            char *uri = g_strconcat("https://", text, NULL);
            if (safe_uri(uri)) return uri;
            g_free(uri);
        }
    }
    g_autofree char *query = g_uri_escape_string(text, NULL, FALSE);
    return g_strconcat("https://duckduckgo.com/?q=", query, NULL);
}

static void notice(struct browser *b, const char *message)
{
    gtk_label_set_text(b->notice, message ? message : "");
    gtk_widget_set_visible(GTK_WIDGET(b->notice), message != NULL);
}

static void refresh(GtkWidget *widget, gpointer data)
{
    struct browser *b = data;
    (void)widget;
    if (!b->view) return;
    if (wk.webkit_web_view_is_loading(b->view)) wk.webkit_web_view_stop_loading(b->view);
    else wk.webkit_web_view_reload(b->view);
}

static void go_back(GtkWidget *widget, gpointer data)
{
    struct browser *b = data;
    (void)widget;
    if (b->view && wk.webkit_web_view_can_go_back(b->view)) wk.webkit_web_view_go_back(b->view);
}

static void go_forward(GtkWidget *widget, gpointer data)
{
    struct browser *b = data;
    (void)widget;
    if (b->view && wk.webkit_web_view_can_go_forward(b->view)) wk.webkit_web_view_go_forward(b->view);
}

static void submit(GtkEntry *entry, gpointer data)
{
    struct browser *b = data;
    g_autofree char *uri = address_uri(gtk_editable_get_text(GTK_EDITABLE(entry)));
    if (!uri) {
        notice(b, "Only HTTP and HTTPS addresses are supported.");
        return;
    }
    notice(b, NULL);
    open_uri(b, uri);
    if (b->view) gtk_widget_grab_focus(GTK_WIDGET(b->view));
}

static void sync_address(WebKitWebView *view, GParamSpec *p, gpointer data)
{
    struct browser *b = data;
    const char *uri = wk.webkit_web_view_get_uri(view);
    (void)p;
    gtk_editable_set_text(GTK_EDITABLE(b->address), uri ? uri : "");
}

static void sync_title(WebKitWebView *view, GParamSpec *p, gpointer data)
{
    struct browser *b = data;
    const char *title = wk.webkit_web_view_get_title(view);
    (void)p;
    g_autofree char *caption = title && *title ? g_strconcat(title, " — " APP_NAME, NULL) : NULL;
    gtk_window_set_title(b->window, caption ? caption : APP_NAME);
}

static void sync_navigation(struct browser *b)
{
    gboolean loading = b->view && wk.webkit_web_view_is_loading(b->view);
    gtk_widget_set_sensitive(b->back, b->view && wk.webkit_web_view_can_go_back(b->view));
    gtk_widget_set_sensitive(b->forward, b->view && wk.webkit_web_view_can_go_forward(b->view));
    gtk_widget_set_sensitive(b->reload, b->view != NULL);
    gtk_button_set_icon_name(GTK_BUTTON(b->reload), loading ? "process-stop-symbolic" : "view-refresh-symbolic");
    gtk_widget_set_tooltip_text(b->reload, loading ? "Stop (Ctrl+R)" : "Reload (Ctrl+R)");
}

static void history_changed(WebKitBackForwardList *list, WebKitBackForwardListItem *item,
                            GList *removed, gpointer data)
{
    (void)list; (void)item; (void)removed;
    sync_navigation(data);
}

static void loading_changed(WebKitWebView *view, WebKitLoadEvent event, gpointer data)
{
    struct browser *b = data;
    (void)view;
    if (event == WEBKIT_LOAD_STARTED) notice(b, NULL);
    sync_navigation(b);
}

static gboolean load_failed(WebKitWebView *view, WebKitLoadEvent event, const char *uri,
                            GError *error, gpointer data)
{
    (void)view; (void)event; (void)uri;
    if (!g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED) &&
        !g_error_matches(error, WEBKIT_POLICY_ERROR, WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE))
        notice(data, error->message);
    return TRUE;
}

static void web_process_terminated(WebKitWebView *view, WebKitWebProcessTerminationReason reason, gpointer data)
{
    (void)view; (void)reason;
    notice(data, "Web process stopped. Reload to try again.");
}

static gboolean decide(WebKitWebView *view, WebKitPolicyDecision *decision,
                       WebKitPolicyDecisionType type, gpointer data)
{
    (void)view; (void)data;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION) {
        WebKitNavigationAction *action = wk.webkit_navigation_policy_decision_get_navigation_action(
            WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        WebKitURIRequest *request = wk.webkit_navigation_action_get_request(action);
        const char *uri = wk.webkit_uri_request_get_uri(request);
        const char *scheme = uri ? g_uri_peek_scheme(uri) : NULL;
        /* Permit common internal iframe navigation, but never launch external apps. */
        if (safe_uri(uri) || (scheme && (!strcmp(scheme, "blob") || !strcmp(scheme, "data"))) ||
            g_strcmp0(uri, "about:srcdoc") == 0) return FALSE;
    } else if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        if (wk.webkit_response_policy_decision_is_mime_type_supported(
                WEBKIT_RESPONSE_POLICY_DECISION(decision))) return FALSE;
        if (wk.webkit_response_policy_decision_is_main_frame_main_resource(
                WEBKIT_RESPONSE_POLICY_DECISION(decision))) notice(data, "Downloads are not supported in this build.");
    }
    wk.webkit_policy_decision_ignore(decision);
    return TRUE;
}

static GtkWidget *tool(const char *icon, const char *label, GCallback handler, struct browser *b)
{
    GtkWidget *w = gtk_button_new_from_icon_name(icon);
    gtk_widget_set_tooltip_text(w, label);
    gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL, label, -1);
    g_signal_connect(w, "clicked", handler, b);
    return w;
}

static gboolean shortcut(GtkEventControllerKey *controller, guint keyval, guint keycode,
                         GdkModifierType modifiers, gpointer data)
{
    struct browser *b = data;
    (void)controller; (void)keycode;
    modifiers &= gtk_accelerator_get_default_mod_mask();
    if (modifiers == GDK_CONTROL_MASK && keyval == GDK_KEY_l) {
        gtk_widget_grab_focus(GTK_WIDGET(b->address));
        gtk_editable_select_region(GTK_EDITABLE(b->address), 0, -1);
    } else if ((modifiers == GDK_CONTROL_MASK && keyval == GDK_KEY_r) ||
               (modifiers == 0 && keyval == GDK_KEY_F5)) {
        refresh(NULL, b);
    } else if (modifiers == GDK_ALT_MASK && keyval == GDK_KEY_Left) {
        go_back(NULL, b);
    } else if (modifiers == GDK_ALT_MASK && keyval == GDK_KEY_Right) {
        go_forward(NULL, b);
    } else if (modifiers == GDK_CONTROL_MASK && (keyval == GDK_KEY_q || keyval == GDK_KEY_w)) {
        gtk_window_close(b->window);
    } else return FALSE;
    return TRUE;
}

static gboolean close_window(GtkWindow *window, gpointer data)
{
    (void)window;
    g_main_loop_quit(data);
    return FALSE;
}

static void open_uri(struct browser *b, const char *uri)
{
    if (b->view) {
        wk.webkit_web_view_load_uri(b->view, uri);
        return;
    }
    if (g_str_equal(uri, HOME_URI)) {
        gtk_editable_set_text(GTK_EDITABLE(b->address), "");
        return;
    }
    if (!load_engine()) {
        notice(b, "Unable to load the system WebKitGTK engine.");
        return;
    }
    gtk_box_remove(b->box, b->empty);
    b->empty = NULL;
    /* Keep this lazy: the blank window does not initialize WebKit settings. */
    g_autoptr(PressureSettings) pressure = wk.webkit_memory_pressure_settings_new();
    wk.webkit_memory_pressure_settings_set_memory_limit(pressure, MEMORY_PRESSURE_MIB);
    wk.webkit_memory_pressure_settings_set_conservative_threshold(pressure, 0.30);
    wk.webkit_memory_pressure_settings_set_strict_threshold(pressure, 0.50);
    wk.webkit_memory_pressure_settings_set_kill_threshold(pressure, 0);
    wk.webkit_memory_pressure_settings_set_poll_interval(pressure, 0.5);
    wk.webkit_network_session_set_memory_pressure_settings(pressure);
    g_autoptr(WebKitWebContext) context = g_object_new(WEBKIT_TYPE_WEB_CONTEXT,
        "memory-pressure-settings", pressure, NULL);
    wk.webkit_web_context_set_cache_model(context, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);
    g_autofree char *data_dir = g_build_filename(g_get_user_data_dir(), "via-lite", NULL);
    g_autofree char *cache_dir = g_build_filename(g_get_user_cache_dir(), "via-lite", NULL);
    g_autoptr(WebKitNetworkSession) session = private_mode ? wk.webkit_network_session_new_ephemeral() :
        wk.webkit_network_session_new(data_dir, cache_dir);
    if (!private_mode) {
        g_autofree char *cookies = g_build_filename(data_dir, "cookies.sqlite", NULL);
        if (g_mkdir_with_parents(data_dir, 0700) == 0)
            wk.webkit_cookie_manager_set_persistent_storage(wk.webkit_network_session_get_cookie_manager(session),
                                                         cookies, WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
    }
    b->view = g_object_new(WEBKIT_TYPE_WEB_VIEW, "web-context", context, "network-session", session, NULL);
    WebKitSettings *settings = wk.webkit_web_view_get_settings(b->view);
    if (no_images) wk.webkit_settings_set_auto_load_images(settings, FALSE);
    if (software) {
        wk.webkit_settings_set_hardware_acceleration_policy(settings, WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
        wk.webkit_settings_set_enable_webgl(settings, FALSE);
    }
    gtk_widget_set_vexpand(GTK_WIDGET(b->view), TRUE);
    gtk_box_append(b->box, GTK_WIDGET(b->view));
    g_signal_connect(b->view, "notify::uri", G_CALLBACK(sync_address), b);
    g_signal_connect(b->view, "notify::title", G_CALLBACK(sync_title), b);
    g_signal_connect(b->view, "load-changed", G_CALLBACK(loading_changed), b);
    g_signal_connect(b->view, "load-failed", G_CALLBACK(load_failed), b);
    g_signal_connect(b->view, "web-process-terminated", G_CALLBACK(web_process_terminated), b);
    g_signal_connect(b->view, "decide-policy", G_CALLBACK(decide), b);
    g_signal_connect(wk.webkit_web_view_get_back_forward_list(b->view), "changed", G_CALLBACK(history_changed), b);
    wk.webkit_web_view_load_uri(b->view, uri);
}

int main(int argc, char **argv)
{
    gboolean version = FALSE;
    const GOptionEntry entries[] = {
        {"software", 0, 0, G_OPTION_ARG_NONE, &software, "Use software rendering (recommended for Xvfb)", NULL},
        {"no-images", 0, 0, G_OPTION_ARG_NONE, &no_images, "Do not automatically load page images", NULL},
        {"private", 0, 0, G_OPTION_ARG_NONE, &private_mode, "Do not keep browsing data or cookies after exit", NULL},
        {"version", 'V', 0, G_OPTION_ARG_NONE, &version, "Print version and exit", NULL},
        {G_OPTION_REMAINING, 0, 0, G_OPTION_ARG_STRING_ARRAY, &urls, "Address", "URL"},
        {0}
    };
    g_autoptr(GOptionContext) options = g_option_context_new(NULL);
    g_autoptr(GError) error = NULL;
    g_option_context_add_main_entries(options, entries, NULL);
    if (!g_option_context_parse(options, &argc, &argv, &error) || (urls && urls[1])) {
        g_printerr("%s\n", error ? error->message : "Only one URL is supported.");
        g_strfreev(urls);
        return 2;
    }
    if (version) {
        if (!load_engine()) {
            g_strfreev(urls);
            return 1;
        }
        g_print("via-lite %s (WebKitGTK %u.%u.%u)\n", VERSION,
                wk.webkit_get_major_version(), wk.webkit_get_minor_version(), wk.webkit_get_micro_version());
        g_strfreev(urls);
        return 0;
    }
    g_autofree char *initial_url = address_uri(urls && urls[0] ? urls[0] : HOME_URI);
    g_strfreev(urls);
    if (!initial_url) {
        g_printerr("Unsupported URL. Use HTTP or HTTPS.\n");
        return 2;
    }
    g_set_prgname("via-lite");
    g_set_application_name(APP_NAME);
    g_setenv("TZ", "Asia/Shanghai", TRUE);
    g_setenv("LANG", "zh_CN.UTF-8", TRUE);
    g_setenv("LC_ALL", "zh_CN.UTF-8", TRUE);
    if (software) {
        /* Avoid software GL's Mesa/LLVM startup overhead on virtual X11 displays. */
        g_setenv("GSK_RENDERER", "cairo", TRUE);
        g_setenv("GDK_DISABLE", "gl,vulkan", TRUE);
        g_setenv("WEBKIT_DISABLE_DMABUF_RENDERER", "1", TRUE);
        g_setenv("WEBKIT_SKIA_ENABLE_CPU_RENDERING", "1", TRUE);
    }
    if (!gtk_init_check()) {
        g_printerr("Cannot open a display. Run from a desktop or use xvfb-run.\n");
        return 1;
    }
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    struct browser b = {0};
    b.window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_title(b.window, APP_NAME);
    gtk_window_set_default_size(b.window, 944, 680);
    g_signal_connect(b.window, "close-request", G_CALLBACK(close_window), loop);

    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_widget_add_css_class(bar, "toolbar");
    gtk_widget_set_margin_start(bar, 6);
    gtk_widget_set_margin_end(bar, 6);
    gtk_widget_set_margin_top(bar, 6);
    gtk_widget_set_margin_bottom(bar, 6);
    b.back = tool("go-previous-symbolic", "Back (Alt+Left)", G_CALLBACK(go_back), &b);
    b.forward = tool("go-next-symbolic", "Forward (Alt+Right)", G_CALLBACK(go_forward), &b);
    b.reload = tool("view-refresh-symbolic", "Reload (Ctrl+R)", G_CALLBACK(refresh), &b);
    gtk_box_append(GTK_BOX(bar), b.back);
    gtk_box_append(GTK_BOX(bar), b.forward);
    gtk_box_append(GTK_BOX(bar), b.reload);
    b.address = GTK_ENTRY(gtk_entry_new());
    gtk_entry_set_placeholder_text(b.address, "Enter a URL or search…");
    gtk_entry_set_input_purpose(b.address, GTK_INPUT_PURPOSE_URL);
    gtk_accessible_update_property(GTK_ACCESSIBLE(b.address), GTK_ACCESSIBLE_PROPERTY_LABEL, "Address", -1);
    gtk_widget_set_hexpand(GTK_WIDGET(b.address), TRUE);
    gtk_box_append(GTK_BOX(bar), GTK_WIDGET(b.address));
    g_signal_connect(b.address, "activate", G_CALLBACK(submit), &b);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_window_set_child(b.window, box);
    gtk_box_append(GTK_BOX(box), bar);
    gtk_box_append(GTK_BOX(box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    b.notice = GTK_LABEL(gtk_label_new(NULL));
    gtk_label_set_xalign(b.notice, 0.0f);
    gtk_label_set_wrap(b.notice, TRUE);
    gtk_widget_set_margin_start(GTK_WIDGET(b.notice), 8);
    gtk_widget_set_margin_end(GTK_WIDGET(b.notice), 8);
    gtk_box_append(GTK_BOX(box), GTK_WIDGET(b.notice));
    notice(&b, NULL);
    b.box = GTK_BOX(box);
    b.empty = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_vexpand(b.empty, TRUE);
    gtk_widget_add_css_class(b.empty, "view");
    gtk_box_append(b.box, b.empty);

    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(shortcut), &b);
    gtk_widget_add_controller(GTK_WIDGET(b.window), keys);
    sync_navigation(&b);
    open_uri(&b, initial_url);
    if (!b.view) gtk_window_set_focus(b.window, GTK_WIDGET(b.address));
    gtk_window_present(b.window);
    g_main_loop_run(loop);
    return 0;
}
