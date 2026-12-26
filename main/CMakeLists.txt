idf_component_register(
    SRCS "main.c" "buzzer.c" "alarm.c" "track.c" "wifi.c" "http_server.c"
    INCLUDE_DIRS "."
    EMBED_FILES "web/index.html" "web/app.js" "web/style.css"
)
