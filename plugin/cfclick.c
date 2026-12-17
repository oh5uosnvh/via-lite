/*
 * cfclick.c — Cloudflare Turnstile 纯插件自动通过（DOM 推导定位，无视觉）
 *
 * 设计要点：
 *  - 不链接 libwebkitgtk / libjavascriptcoregtk：全部 dlopen(RTLD_NOLOAD) 取符号，
 *    保持 via-lite “空白启动不映射引擎” 的特性。
 *  - 定位不依赖站点、不用固定屏幕坐标：
 *      1) 优先用 light DOM 中的 input[id^="cf-chl-widget-"] 向上找承载卡片；
 *      2) 退化用 src 含 challenges.cloudflare.com / turnstile 的 iframe；
 *      3) 点击点 = 卡片左上角 + Turnstile 组件规范内偏移（复选框位于组件
 *         左侧约 10% 宽、垂直中线）。这是组件自身的布局规范，与站点无关。
 *  - 多轮状态机：允许“点了没过 → CF 重载 → 复选框再次出现 → 继续点”。
 *  - 自动区分：探测不到挑战组件即认为无需点击（自动通过）。
 *  - 可选 --auto-login <json>: 过盾后用 DOM 填表提交（不依赖坐标）。
 */

#define _GNU_SOURCE
#include <gtk/gtk.h>
#include <webkit/webkit.h>
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <dlfcn.h>

#ifdef GDK_WINDOWING_X11
#include <gdk/x11/gdkx.h>
#include <X11/Xlib.h>
#include <X11/extensions/XTest.h>
#endif

#ifdef __GNUC__
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

/* 探针：只报告状态，不做决策。返回 JSON:
 * {state:"none|present|passed|scroll", widget:"<复选框实例id>", token:"<前24位>", x,y,w,h,why}
 * widget 用于区分"同一个复选框"与"CF 重载后的新复选框"——插件据此决定是否再点。
 * 坐标是视口 CSS 像素。 */
#define CF_PROBE_JS \
"(()=>{" \
"const R=(o)=>JSON.stringify(o);" \
"const resp=document.querySelector('textarea[name=\"cf-turnstile-response\"],input[name=\"cf-turnstile-response\"],input[id^=\"cf-chl-widget-\"]');" \
"const widget=resp?(resp.id||resp.name||'w'):'';" \
"const token=resp&&resp.value?resp.value:'';" \
"if(token.length>10)return R({state:'passed',widget:widget,token:token.slice(0,24)});" \
"let box=null,why='';" \
"const fs=[...document.querySelectorAll('iframe')];" \
"const f=fs.find(e=>/challenges\\.cloudflare\\.com|turnstile/i.test(e.src||''));" \
"if(f){const b=f.getBoundingClientRect();if(b.width>=100&&b.height>=30){box=b;why='iframe';}}" \
"if(!box&&resp){let el=resp.parentElement;while(el){const b=el.getBoundingClientRect();" \
"if(b.width>=120&&b.height>=36&&b.width<=window.innerWidth+40){box=b;why='ancestor';break;}el=el.parentElement;}}" \
"if(!box&&document.querySelector('#challenge-stage')){const b=document.querySelector('#challenge-stage').getBoundingClientRect();if(b.width>=120&&b.height>=36){box=b;why='stage';}}" \
"if(!box)return R({state:'none',widget:widget});" \
"if(box.top<0||box.bottom>(window.innerHeight||0)){window.scrollTo(0,Math.max(0,box.top-80));return R({state:'scroll',widget:widget});}" \
"return R({state:'present',widget:widget,x:+(box.left+24).toFixed(1),y:+(box.top+box.height*0.77).toFixed(1),w:box.width|0,h:box.height|0,why:why});" \
"})()"

/* 用 DOM 填表并提交（不点坐标）。 */
static const char *LOGIN_JS_TMPL =
"(()=>{" \
"const all=[...document.querySelectorAll('input,textarea')];" \
"const pw=all.find(e=>e.type==='password'||/pass/i.test(e.name||e.id||''));" \
"if(!pw)return 'no-password-field';" \
"const email=all.find(e=>e!==pw&&(/email|user|account|mail|login|phone|mobile/i.test((e.type||'')+(e.name||'')+(e.id||'')+(e.placeholder||''))))" \
"||all.find(e=>e!==pw&&(e.type==='text'||e.type==='email'||e.type==='tel'));" \
"if(!email)return 'no-email-field';" \
"const set=(el,v)=>{const p=el instanceof HTMLTextAreaElement?HTMLTextAreaElement.prototype:HTMLInputElement.prototype;" \
"const d=Object.getOwnPropertyDescriptor(p,'value');d.set.call(el,v);" \
"el.dispatchEvent(new Event('input',{bubbles:true}));el.dispatchEvent(new Event('change',{bubbles:true}));};" \
"set(email,__EMAIL__);set(pw,__PASS__);" \
"const btn=[...document.querySelectorAll('button,input[type=submit],[role=button]')]" \
".find(b=>/登录|登陆|登 入|log\\s*in|sign\\s*in|submit|继续|cont/i.test((b.innerText||b.value||b.getAttribute('aria-label')||'')));" \
"if(btn){btn.click();return 'clicked-button';}" \
"if(pw.form){if(pw.form.requestSubmit){pw.form.requestSubmit();}else{pw.form.submit();}return 'submitted-form';}" \
"return 'no-submit';" \
"})()";

static void (*p_eval)(WebKitWebView *, const char *, gssize, const char *, const char *,
                      GCancellable *, GAsyncReadyCallback, gpointer);
static void *(*p_eval_finish)(WebKitWebView *, GAsyncResult *, GError **);
static char *(*p_jsc_str)(void *);
static const char *(*p_get_title)(WebKitWebView *);

static gboolean resolve_webkit(void)
{
    if (p_eval) return TRUE;
    void *w = dlopen("libwebkitgtk-6.0.so.4", RTLD_LAZY | RTLD_NOLOAD);
    if (!w) w = dlopen("libwebkitgtk-6.0.so.4", RTLD_LAZY);
    if (!w) return FALSE;
    p_eval = dlsym(w, "webkit_web_view_evaluate_javascript");
    p_eval_finish = dlsym(w, "webkit_web_view_evaluate_javascript_finish");
    p_get_title = dlsym(w, "webkit_web_view_get_title");
    if (!p_eval || !p_eval_finish) return FALSE;
    void *j = dlopen("libjavascriptcoregtk-6.0.so.1", RTLD_LAZY | RTLD_NOLOAD);
    if (!j) j = dlopen("libjavascriptcoregtk-6.0.so.1", RTLD_LAZY);
    if (!j) return FALSE;
    p_jsc_str = dlsym(j, "jsc_value_to_string");
    return p_jsc_str != NULL;
}

struct cf_state {
    GtkWindow *window;
    WebKitWebView *view;
    guint timer;
    gint rounds;
    gint clicks;
    gint inst_clicks;
    gint none_streak;
    gboolean busy;
    gboolean passed;
    gboolean login_done;
    gint login_tries;
    gchar *email;
    gchar *pass;
    gint64 deadline;
    gint64 last_click;
    gchar *last_token;
    gchar *last_widget;
    gint same_count;
};

static struct cf_state *cf;

static gboolean x11_ok(void)
{
#ifdef GDK_WINDOWING_X11
    GdkDisplay *d = gdk_display_get_default();
    return d && GDK_IS_X11_DISPLAY(d);
#else
    return 0;
#endif
}

static void do_click(GtkWidget *view, GtkWidget *window, double cx, double cy)
{
#ifdef GDK_WINDOWING_X11
    /* WebView 在窗口内的偏移：累加其上方所有兄弟控件高度（工具栏/分隔线/提示条） */
    int off_y = 0, off_x = 0;
    GtkWidget *parent = gtk_widget_get_parent(view);
    if (parent) {
        for (GtkWidget *c = gtk_widget_get_first_child(parent); c && c != view;
             c = gtk_widget_get_next_sibling(c))
            off_y += gtk_widget_get_height(c);
        graphene_rect_t vb;
        if (gtk_widget_compute_bounds(parent, window, &vb)) { off_x += (int)vb.origin.x; off_y += (int)vb.origin.y; }
    }
    graphene_point_t wp = GRAPHENE_POINT_INIT((float)(off_x + cx), (float)(off_y + cy));
    GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(window));
    if (!s) return;
    Display *dpy = gdk_x11_display_get_xdisplay(gdk_surface_get_display(s));
    Window xid = gdk_x11_surface_get_xid(s);
    int rx = 0, ry = 0; Window ch = 0;
    XTranslateCoordinates(dpy, xid, DefaultRootWindow(dpy), 0, 0, &rx, &ry, &ch);
    int px = rx + (int)lroundf(wp.x), py = ry + (int)lroundf(wp.y);
    g_message("[cfclick] click map css(%.0f,%.0f) + off(%d,%d) -> win(%.0f,%.0f)", cx, cy, off_x, off_y, wp.x, wp.y);
    XRaiseWindow(dpy, xid);
    XSetInputFocus(dpy, xid, RevertToParent, CurrentTime);
    XFlush(dpy);
    int sx = px - 26, sy = py + 18;
    for (int i = 0; i <= 6; i++) {
        double t = i / 6.0;
        XTestFakeMotionEvent(dpy, -1, (int)lround(sx + (px - sx) * t), (int)lround(sy + (py - sy) * t), 0);
        XFlush(dpy); g_usleep(12000);
    }
    XTestFakeMotionEvent(dpy, -1, px, py, 0); XFlush(dpy);
    g_usleep(160000);
    XTestFakeButtonEvent(dpy, 1, True, 0); XFlush(dpy);
    g_usleep(50000);
    XTestFakeButtonEvent(dpy, 1, False, 0); XFlush(dpy);
#endif
}

/* ---------- JSON 轻解析 ---------- */
static char *jstr(const char *json, const char *key)
{
    char pat[64]; snprintf(pat, sizeof pat, "\"%s\":\"", key);
    const char *p = strstr(json, pat);
    if (!p) return NULL;
    p += strlen(pat);
    const char *e = strchr(p, '"');
    if (!e) return NULL;
    return g_strndup(p, e - p);
}
static double jnum(const char *json, const char *key, double def)
{
    char pat[64]; snprintf(pat, sizeof pat, "\"%s\":", key);
    const char *p = strstr(json, pat);
    if (!p) return def;
    return atof(p + strlen(pat));
}

static gchar *js_escape(const char *s)
{
    GString *o = g_string_new("\"");
    for (; s && *s; s++) {
        if (*s == '"' || *s == '\\') g_string_append_c(o, '\\'), g_string_append_c(o, *s);
        else if (*s == '\n') g_string_append(o, "\\n");
        else g_string_append_c(o, *s);
    }
    g_string_append_c(o, '"');
    return g_string_free(o, FALSE);
}

/* ---------- 异步回调 ---------- */
static void eval_cb(GObject *src, GAsyncResult *res, gpointer data);

static void schedule(guint ms);
static gboolean tick(gpointer data);

static void probe_again(struct cf_state *s)
{
    if (s->busy) return;
    s->busy = TRUE;
    p_eval(s->view, CF_PROBE_JS, -1, NULL, NULL, NULL, eval_cb, s);
}

static void start_login(struct cf_state *s)
{
    if (!s->email || !s->pass || s->login_tries >= 6) return;
    s->login_tries++;
    g_autofree gchar *e = js_escape(s->email);
    g_autofree gchar *p = js_escape(s->pass);
    GString *out = g_string_new(LOGIN_JS_TMPL);
    for (int k = 0; k < 2; k++) {
        const char *ph = k == 0 ? "__EMAIL__" : "__PASS__";
        const char *val = k == 0 ? e : p;
        gchar *pos = strstr(out->str, ph);
        if (pos) { gsize off = pos - out->str; g_string_erase(out, off, strlen(ph)); g_string_insert(out, off, val); }
    }
    s->busy = TRUE;
    p_eval(s->view, out->str, -1, NULL, NULL, NULL, eval_cb, s);
    g_string_free(out, TRUE);
}

static gboolean login_retry_cb(gpointer d)
{
    struct cf_state *s = d;
    if (!s->login_done) start_login(s);
    return G_SOURCE_REMOVE;
}

static void eval_cb(GObject *src, GAsyncResult *res, gpointer data)
{
    struct cf_state *s = data;
    GError *err = NULL;
    void *val = p_eval_finish(WEBKIT_WEB_VIEW(src), res, &err);
    s->busy = FALSE;
    if (!val) {
        if (err) { g_message("[cfclick] eval error: %s", err->message); g_error_free(err); }
        return;
    }
    char *text = p_jsc_str(val);
    g_object_unref(val);
    if (!text) return;
    s->rounds++;

    if (g_str_has_prefix(text, "clicked-button") || g_str_has_prefix(text, "submitted-form")) {
        g_message("[cfclick] login: %s (try %d)", text, s->login_tries);
        s->login_done = TRUE;
        g_free(text);
        return;
    }
    if (g_str_has_prefix(text, "no-") && !strstr(text, "\"state\"")) {
        g_message("[cfclick] login pending: %s (try %d)", text, s->login_tries);
        g_free(text);
        if (s->login_tries < 6) g_timeout_add(2500, login_retry_cb, s);
        return;
    }

    char *state = jstr(text, "state");
    char *widget = jstr(text, "widget");
    if (g_strcmp0(state, "passed") == 0) {
        char *tok = jstr(text, "token");
        if (g_strcmp0(tok, s->last_token) != 0) {
            g_free(s->last_token); s->last_token = g_strdup(tok ? tok : "");
            g_message("[cfclick] 状态=已过盾(token=%.8s) 累计点击=%d -> 下一步", tok ? tok : "-", s->clicks);
            if (s->email && s->login_tries < 8) start_login(s);
        }
        g_free(tok);
    } else if (g_strcmp0(state, "none") == 0) {
        if (s->clicks > 0 && !s->passed) {
            s->passed = TRUE;
            g_message("[cfclick] 状态=挑战消失(可能已进入页面) 累计点击=%d", s->clicks);
            if (s->email && s->login_tries < 8) start_login(s);
        }
    } else if (g_strcmp0(state, "present") == 0) {
        double x = jnum(text, "x", 0), y = jnum(text, "y", 0);
        if (g_strcmp0(widget, s->last_widget) != 0) {
            /* 新出现的复选框 -> 点一次 */
            g_message("[cfclick] 检测到新复选框(%s) -> 点击 #%d @(%.0f,%.0f)", widget ? widget : "?", s->clicks + 1, x, y);
            do_click(GTK_WIDGET(s->view), GTK_WIDGET(s->window), x, y);
            s->clicks++;
            s->same_count = 0;
            g_free(s->last_widget); s->last_widget = g_strdup(widget ? widget : "");
        } else {
            /* 同一复选框仍是未勾选状态：说明刚才那下没生效，稳定若干次后重试一次 */
            s->same_count++;
            if (s->same_count >= 8) {
                g_message("[cfclick] 复选框仍未勾选(稳定%d次) -> 重试点击 #%d", s->same_count, s->clicks + 1);
                do_click(GTK_WIDGET(s->view), GTK_WIDGET(s->window), x, y);
                s->clicks++;
                s->same_count = 0;
            } else {
                g_message("[cfclick] 监控中：复选框未勾选，等待生效(%d)", s->same_count);
            }
        }
    }
    g_free(widget);
    g_free(state);
    schedule(500);   /* 采样节拍，仅用于观察状态，不决定是否点击 */
}


static void schedule(guint ms)
{
    if (!cf) return;
    if (cf->timer) g_source_remove(cf->timer);
    cf->timer = g_timeout_add(ms, tick, cf);
}

static gboolean tick(gpointer data)
{
    struct cf_state *s = data;
    if (g_get_monotonic_time() > s->deadline) {
        g_message("[cfclick] timeout (rounds=%d clicks=%d)", s->rounds, s->clicks);
        s->timer = 0;
        return G_SOURCE_REMOVE;
    }
    if (s->login_done && s->none_streak >= 4) {
        g_message("[cfclick] finished: login done, no challenge remaining");
        s->timer = 0;
        return G_SOURCE_REMOVE;
    }
    probe_again(s);
    return G_SOURCE_CONTINUE;
}

static void arm(struct cf_state *s, guint first_ms)
{
    if (!resolve_webkit()) { g_message("[cfclick] webkit symbols unavailable"); return; }
    s->deadline = g_get_monotonic_time() + 150 * G_TIME_SPAN_SECOND;
    if (s->timer) g_source_remove(s->timer);
    s->timer = g_timeout_add(first_ms ? first_ms : 2000, tick, s);
}

static void on_load_changed(WebKitWebView *v, WebKitLoadEvent ev, gpointer d)
{
    (void)v; struct cf_state *s = d;
    if (ev != WEBKIT_LOAD_FINISHED || s->passed) return;
    arm(s, 2500);
}

static void on_title(GObject *o, GParamSpec *ps, gpointer d)
{
    (void)o; (void)ps; struct cf_state *s = d;
    if (s->passed || s->timer || !p_get_title) return;
    const char *t = p_get_title(s->view);
    if (t && (strstr(t, "Just a moment") || strstr(t, "Attention Required") ||
              strstr(t, "Verifying") || strstr(t, "security verification")))
        arm(s, 700);
}

void cfautoclick_attach(GtkWindow *window, WebKitWebView *view);
void cfautoclick_set_login(const char *email, const char *pass);

void cfautoclick_set_login(const char *email, const char *pass)
{
    if (!cf) cf = g_new0(struct cf_state, 1);
    cf->email = g_strdup(email);
    cf->pass = g_strdup(pass);
}

void cfautoclick_attach(GtkWindow *window, WebKitWebView *view)
{
    if (!x11_ok()) { g_message("[cfclick] not X11, disabled"); return; }
    if (!cf) cf = g_new0(struct cf_state, 1);
    cf->window = window;
    cf->view = view;
    g_signal_connect(view, "load-changed", G_CALLBACK(on_load_changed), cf);
    g_signal_connect(view, "notify::title", G_CALLBACK(on_title), cf);
    g_message("[cfclick] attached (pure DOM locator)");
}
