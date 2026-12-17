CC ?= cc
STRIP ?= strip
PKG_CONFIG ?= pkg-config
PREFIX ?= /usr/local
PKGS = gtk4 webkitgtk-6.0
CFLAGS ?= -Os -g0
CFLAGS += -std=c11 -Wall -Wextra -Werror=implicit-function-declaration -fstack-protector-strong -ffunction-sections -fdata-sections
LDFLAGS += -Wl,--gc-sections,-z,relro,-z,now

.PHONY: all clean install stripped deb cf
all: via-lite

# 带 Turnstile 自动点击插件的构建（不改动基础源码）
cf: via-lite.c plugin/cfclick.c plugin/apply-plugin.py
	cp via-lite.c via-lite.cf.c
	python3 plugin/apply-plugin.py via-lite.cf.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $$($(PKG_CONFIG) --cflags $(PKGS)) $(LDFLAGS) -o via-lite-cf via-lite.cf.c plugin/cfclick.c $$($(PKG_CONFIG) --libs gtk4) -ldl -lXtst -lX11 -lm
	$(STRIP) --strip-unneeded via-lite-cf

via-lite: via-lite.c
	$(CC) $(CPPFLAGS) $(CFLAGS) $$($(PKG_CONFIG) --cflags $(PKGS)) $(LDFLAGS) -o $@ $< $$($(PKG_CONFIG) --libs gtk4) -ldl

via-lite-stripped: via-lite
	cp $< $@
	$(STRIP) --strip-unneeded $@

stripped: via-lite-stripped

deb: via-lite-stripped package-deb.sh
	sh package-deb.sh ./via-lite-stripped

install: via-lite
	install -D -m 0755 via-lite $(DESTDIR)$(PREFIX)/bin/via-lite

clean:
	$(RM) via-lite via-lite-stripped via-lite-cf via-lite.cf.c
