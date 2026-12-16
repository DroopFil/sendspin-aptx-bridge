# Status page on the Sendspin server's port; see include/web_ui.h.
# core/web_json.c (the JSON document, the request parser) is pure and also
# built by the host tests (test/host/web_ui).
#
# Sources are compiled only with CONFIG_BRIDGE_WEB_UI; requirements are
# listed unconditionally, since ESP-IDF resolves them before the
# configuration is known.

set(srcs)
set(embed)
if(CONFIG_BRIDGE_WEB_UI)
    list(APPEND srcs "core/web_json.c" "web_ui.c")
    # The page, in flash as it is (a few KB).
    set(embed "web_page.html")
endif()

idf_component_register(
    SRCS ${srcs}
    INCLUDE_DIRS "include" "core"
    EMBED_TXTFILES ${embed}
    REQUIRES
        bt_source   # web_json.h uses the search list's types (bt_disc_list.h, pure)
    PRIV_REQUIRES
        config
        esp_http_server
        freertos
        log
        lwip        # the request's local address: through the own access point or not
        ota
        sendspin_player)
