#!/usr/bin/env python3
"""把 cfclick 插件接进 via-lite.c（幂等）。适配 dlopen 懒加载版源码。"""
import re
import sys
import pathlib

path = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else "via-lite.c")
src = path.read_text()

if "cfautoclick_attach" in src:
    print("already patched, skip")
    sys.exit(0)


def fail(msg):
    sys.exit(f"patch failed: {msg}")


# 1) 开关变量
m = re.search(r"static gboolean software, private_mode(?:, no_images)?;", src)
if not m:
    fail("settings globals not found")
src = src[:m.start()] + m.group(0)[:-1] + ", auto_cf;  /* plugin */" + src[m.end():]

# 1b) 自动登录路径变量
anchor_globals = "static gchar **urls;"
if anchor_globals not in src:
    fail("urls global not found")
src = src.replace(anchor_globals, anchor_globals + '\nstatic gchar *auto_login_path;  /* plugin */', 1)

# 2) 命令行选项
anchor = re.search(r'^\s*\{"version", \'V\'.*$', src, re.M)
if not anchor:
    fail("version option entry not found")
opts = ('        {"auto-cf", 0, 0, G_OPTION_ARG_NONE, &auto_cf, "Auto-pass Cloudflare Turnstile via DOM", NULL},  /* plugin */\n'
        '        {"auto-login", 0, 0, G_OPTION_ARG_FILENAME, &auto_login_path, "Fill and submit login form (JSON: email/password)", "FILE"},  /* plugin */\n')
src = src[:anchor.start()] + opts + src[anchor.start():]

# 3) 声明
decl = "static void open_uri(struct browser *b, const char *uri);"
if decl not in src:
    fail("open_uri declaration not found")
src = src.replace(decl, decl +
                  "\nvoid cfautoclick_attach(GtkWindow *window, WebKitWebView *view);  /* plugin */"
                  "\nvoid cfautoclick_set_login(const char *email, const char *pass);  /* plugin */", 1)

# 4) 挂载点
hook_ctx = ('    g_signal_connect(wk.webkit_web_view_get_back_forward_list(b->view), "changed", '
            'G_CALLBACK(history_changed), b);\n    wk.webkit_web_view_load_uri(b->view, uri);')
if hook_ctx not in src:
    fail("open_uri load anchor not found")
hook = ('    g_signal_connect(wk.webkit_web_view_get_back_forward_list(b->view), "changed", '
        'G_CALLBACK(history_changed), b);\n'
        '    if (auto_cf) cfautoclick_attach(b->window, b->view);  /* plugin */\n'
        '    if (auto_cf && auto_login_path) {  /* plugin: minimal JSON read */\n'
        '        gchar *c = NULL; gsize n = 0;\n'
        '        if (g_file_get_contents(auto_login_path, &c, &n, NULL)) {\n'
        '            gchar *em = NULL, *pw = NULL;\n'
        '            const gchar *k1 = strstr(c, "\\"email\\""), *k2 = strstr(c, "\\"password\\"");\n'
        '            if (k1 && (k1 = strchr(k1, \':\')) && (k1 = strchr(k1, \'"\'))) {\n'
        '                const gchar *q = strchr(k1 + 1, \'"\'); if (q) em = g_strndup(k1 + 1, q - k1 - 1);\n'
        '            }\n'
        '            if (k2 && (k2 = strchr(k2, \':\')) && (k2 = strchr(k2, \'"\'))) {\n'
        '                const gchar *q = strchr(k2 + 1, \'"\'); if (q) pw = g_strndup(k2 + 1, q - k2 - 1);\n'
        '            }\n'
        '            if (em && pw) cfautoclick_set_login(em, pw);\n'
        '            g_free(em); g_free(pw); g_free(c);\n'
        '        }\n'
        '    }\n'
        '    wk.webkit_web_view_load_uri(b->view, uri);')
src = src.replace(hook_ctx, hook, 1)

path.write_text(src)
print("patched", path)
