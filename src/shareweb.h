/* shareweb: the web player's files (share/player.html, .css, .js), NUL-terminated, put into the program at
 * build time by share/embed.c ($(BUILD)/gen/shareweb.c), so the page needs nothing next to the program. */
#ifndef TB_SHAREWEB_H
#define TB_SHAREWEB_H

extern const char tb_web_html[], tb_web_css[], tb_web_js[];

#endif
