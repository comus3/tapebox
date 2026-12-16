# tapebox: an audio recorder for calls on PipeWire (microphone + call + other sounds, a mixer, files).
# Strict rules: strict.mk.
#   make / make check / make install PREFIX=... / make install-flat DEST=dir   (BUILD=dir for the objects)
#   the graphical window (gui/, Python + GTK 4) is installed with the rest; it is optional at run time
#   make WERROR=1 : every warning is an error (what CI runs)
#   make SCRIBE= : without the transcriber;  make VOICE= : the transcriber without the speaker model
HERE := $(dir $(realpath $(lastword $(MAKEFILE_LIST))))
include $(HERE)strict.mk
# Warnings stop the build only with WERROR=1 (development and CI): another compiler version warns about
# other things, and that must not keep anybody from building a release.
WERROR ?=
ifeq ($(WERROR),)
STRICT_CFLAGS := $(filter-out -Werror,$(STRICT_CFLAGS))
endif

BUILD ?= $(HERE)build
DEST ?= $(HOME)/.local/lib/tapebox
PREFIX ?= /usr/local
DESTDIR ?=
VERSION := $(shell cat $(HERE)VERSION)
PKGS := libpipewire-0.3 sndfile
# The transcriber (tapebox-scribe: `tapebox transcribe`) is a program of its own, so that the recorder
# stays small: built when whisper.cpp (1.9.2 or newer) and libsamplerate are installed, and with the speaker model
# (the voices inside one file told apart) when onnxruntime is too. SCRIBE= / VOICE= turn them off.
SCRIBE ?= $(shell pkg-config --exists 'whisper >= 1.9.2' samplerate && echo yes)
VOICE ?= $(if $(SCRIBE),$(shell pkg-config --exists libonnxruntime && echo yes))
SCRIBE_PKGS := $(if $(SCRIBE),whisper samplerate sndfile $(if $(VOICE),libonnxruntime))
# the libraries' headers are theirs to fix: system headers, so every strict warning stays on our own code
PKG_CFLAGS := $(patsubst -I%,-isystem %,$(shell pkg-config --cflags $(PKGS) $(SCRIBE_PKGS)))
PKG_LIBS := $(shell pkg-config --libs $(PKGS)) -lm -lpthread
SCRIBE_LIBS := $(if $(SCRIBE),$(shell pkg-config --libs $(SCRIBE_PKGS)) -lm -lpthread)
CFLAGS := $(STRICT_CFLAGS) -I$(HERE)src -I$(HERE)tests $(PKG_CFLAGS) $(if $(VOICE),-DTB_HAVE_VOICE) -DTAPEBOX_VERSION='"$(VERSION)"'

MODULES := util conf ring mixer route names files resample writer status paths engine conn client bar transcript jread subs share sharehtml
# the terminal UI's modules (tapebox-ui is linked from these once it exists) and their tests
UI_MODULES := term tinput tty kids uilink conn util conf jread uimodel recs transcript cassette uiview uiview_mixer uiview_lists uiview_res uiio uires logo uilayout
# playback: its own pipewire user, so only the tests and helpers that need it link these
PLAY_MODULES := util ring play
# tapebox-ui: the UI's modules, the player's and the program's own files
UIAPP_MODULES := $(UI_MODULES) paths ring play ui uiact uirecs
SCRIBE_MODULES := util conf paths conn audio jread transcript cluster known chunk gaps $(if $(VOICE),fbank voice)
PROGRAMS := tapebox tapebox-ui $(if $(SCRIBE),tapebox-scribe)
TESTS := test_util test_conf test_mixer test_route test_files test_status test_bar test_subs test_share test_sharehtml test_resample
UI_TESTS := test_term test_tinput test_tty test_kids test_link test_uimodel test_recs test_uiview test_uiio test_uires test_logo test_uilayout
SCRIBE_TESTS := $(if $(SCRIBE),test_jread test_transcript test_cluster test_audio test_chunk test_gaps $(if $(VOICE),test_fbank))
PLAY_TESTS := test_play
HELPERS := tonegen measure
PLAY_HELPERS := playit
SCRIBE_HELPERS := $(if $(SCRIBE),splice)

.PHONY: all check check-gui check-live install install-flat clean
all: $(PROGRAMS:%=$(BUILD)/%)
	@$(if $(SCRIBE),true,echo "tapebox: built without transcription (it needs whisper.cpp 1.9.2 or newer and libsamplerate, seen by pkg-config)")

$(BUILD) $(BUILD)/san:
	mkdir -p $@

$(BUILD)/%.o: $(HERE)src/%.c $(wildcard $(HERE)src/*.h) $(HERE)VERSION | $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

# the web player (share/player.*) goes into the program as C arrays, made by our own small generator
WEB := $(HERE)share/player.html $(HERE)share/player.css $(HERE)share/player.js
$(BUILD)/embed: $(HERE)share/embed.c | $(BUILD)
	$(CC) $(STRICT_CFLAGS) $(STRICT_LDFLAGS) $< -o $@
$(BUILD)/gen/shareweb.c: $(WEB) $(BUILD)/embed
	mkdir -p $(BUILD)/gen
	$(BUILD)/embed $@ tb_web_html $(HERE)share/player.html tb_web_css $(HERE)share/player.css tb_web_js $(HERE)share/player.js
$(BUILD)/shareweb.o: $(BUILD)/gen/shareweb.c $(HERE)src/shareweb.h
	$(CC) $(GENERATED_CFLAGS) -I$(HERE)src -c $< -o $@
$(BUILD)/san/shareweb.o: $(BUILD)/gen/shareweb.c $(HERE)src/shareweb.h | $(BUILD)/san
	$(CC) $(GENERATED_CFLAGS) $(SAN_FLAGS) -I$(HERE)src -c $< -o $@

$(BUILD)/tapebox: $(BUILD)/tapebox.o $(MODULES:%=$(BUILD)/%.o) $(BUILD)/shareweb.o
	$(CC) $(STRICT_LDFLAGS) $^ $(PKG_LIBS) -o $@
$(BUILD)/tapebox-ui: $(UIAPP_MODULES:%=$(BUILD)/%.o)
	$(CC) $(STRICT_LDFLAGS) $^ $(PKG_LIBS) -o $@
$(BUILD)/tapebox-scribe: $(BUILD)/scribe.o $(BUILD)/follow.o $(SCRIBE_MODULES:%=$(BUILD)/%.o)
	$(CC) $(STRICT_LDFLAGS) $^ $(SCRIBE_LIBS) -o $@

# the follower's fault hook (TAPEBOX_TEST_LIVE_FAIL) exists in the tests' build only
$(BUILD)/san/follow.o: CFLAGS += -DTB_TEST_HOOKS
$(BUILD)/san/%.o: $(HERE)src/%.c $(wildcard $(HERE)src/*.h) $(HERE)VERSION | $(BUILD)/san
	$(CC) $(CFLAGS) $(SAN_FLAGS) -c $< -o $@
$(BUILD)/san/tapebox: $(BUILD)/san/tapebox.o $(MODULES:%=$(BUILD)/san/%.o) $(BUILD)/san/shareweb.o
	$(CC) $(SAN_FLAGS) $^ $(PKG_LIBS) -o $@
$(BUILD)/san/tapebox-ui: $(UIAPP_MODULES:%=$(BUILD)/san/%.o)
	$(CC) $(SAN_FLAGS) $^ $(PKG_LIBS) -o $@
$(BUILD)/san/tapebox-scribe: $(BUILD)/san/scribe.o $(BUILD)/san/follow.o $(SCRIBE_MODULES:%=$(BUILD)/san/%.o)
	$(CC) $(SAN_FLAGS) $^ $(SCRIBE_LIBS) -o $@
$(SCRIBE_TESTS:%=$(BUILD)/san/%): $(BUILD)/san/%: $(HERE)tests/%.c $(wildcard $(HERE)tests/*.h) $(SCRIBE_MODULES:%=$(BUILD)/san/%.o)
	$(CC) $(CFLAGS) $(SAN_FLAGS) $(filter %.c %.o,$^) $(SCRIBE_LIBS) -o $@
$(UI_TESTS:%=$(BUILD)/san/%): $(BUILD)/san/%: $(HERE)tests/%.c $(wildcard $(HERE)tests/*.h) $(UI_MODULES:%=$(BUILD)/san/%.o)
	$(CC) $(CFLAGS) -DTB_TEST_DATA='"$(HERE)tests/data"' $(SAN_FLAGS) $(filter %.c %.o,$^) -lm -o $@
$(PLAY_TESTS:%=$(BUILD)/san/%): $(BUILD)/san/%: $(HERE)tests/%.c $(wildcard $(HERE)tests/*.h) $(PLAY_MODULES:%=$(BUILD)/san/%.o)
	$(CC) $(CFLAGS) $(SAN_FLAGS) $(filter %.c %.o,$^) $(PKG_LIBS) -o $@
# the end-to-end test's player: plays a file through the playback module the way the UI drives it
$(PLAY_HELPERS:%=$(BUILD)/san/%): $(BUILD)/san/%: $(HERE)tests/%.c $(PLAY_MODULES:%=$(BUILD)/san/%.o)
	$(CC) $(CFLAGS) $(SAN_FLAGS) $(filter %.c %.o,$^) $(PKG_LIBS) -o $@
$(BUILD)/san/test_%: $(HERE)tests/test_%.c $(wildcard $(HERE)tests/*.h) $(MODULES:%=$(BUILD)/san/%.o) $(BUILD)/san/shareweb.o
	$(CC) $(CFLAGS) -DTB_TEST_DATA='"$(HERE)tests/data"' $(SAN_FLAGS) $(filter %.c %.o,$^) $(PKG_LIBS) -o $@
# the end-to-end test's fake microphone / apps and its file measuring tool
$(HELPERS:%=$(BUILD)/san/%): $(BUILD)/san/%: $(HERE)tests/%.c | $(BUILD)/san
	$(CC) $(CFLAGS) $(SAN_FLAGS) $< $(PKG_LIBS) -o $@
# the transcriber's test builds its recordings out of the speech in tests/data with this
$(SCRIBE_HELPERS:%=$(BUILD)/san/%): $(BUILD)/san/%: $(HERE)tests/%.c | $(BUILD)/san
	$(CC) $(CFLAGS) $(SAN_FLAGS) $< $(SCRIBE_LIBS) -o $@

# unit tests, then the end-to-end tests: the sanitized program on a PipeWire of its own (a private
# daemon in a scratch directory, no devices, no session manager): never the user's sound. The
# transcriber's (tests/scribe.sh) writes down real speech on the processor with Whisper's smallest
# model; it says so and passes when the models are not there (TAPEBOX_MODELS, scripts/tapebox-models).
# tests/live.sh: the same for the transcriber that follows a recording while it is made; tests/livepw.sh:
# the whole chain (engine, follower, final pass) on a private PipeWire, a fake microphone saying real speech.
# leak reports that live inside libpipewire (see tests/lsan.supp) are not ours: suppressed, everything else reports
export LSAN_OPTIONS := suppressions=$(HERE)tests/lsan.supp
check: $(TESTS:%=$(BUILD)/san/%) $(UI_TESTS:%=$(BUILD)/san/%) $(PLAY_TESTS:%=$(BUILD)/san/%) $(PLAY_HELPERS:%=$(BUILD)/san/%) $(SCRIBE_TESTS:%=$(BUILD)/san/%) $(PROGRAMS:%=$(BUILD)/san/%) \
       $(HELPERS:%=$(BUILD)/san/%) $(SCRIBE_HELPERS:%=$(BUILD)/san/%)
	@for t in $(TESTS) $(UI_TESTS) $(PLAY_TESTS) $(SCRIBE_TESTS); do nice $(BUILD)/san/$$t || exit 1; done
	@TAPEBOX_BIN=$(BUILD)/san/tapebox TAPEBOX_TEST_BIN=$(BUILD)/san nice $(HERE)tests/e2e.sh
	@TAPEBOX_BIN=$(BUILD)/san/tapebox nice $(HERE)tests/share.sh
	@nice python3 -I $(HERE)tests/uifix.py $(BUILD)/san $(BUILD)/san
	@$(if $(SCRIBE),TAPEBOX_BIN=$(BUILD)/san/tapebox TAPEBOX_TEST_BIN=$(BUILD)/san nice $(HERE)tests/scribe.sh,echo "tapebox: built without the transcriber (whisper.cpp 1.9.2 or newer, or libsamplerate, is not installed)")
	@$(if $(SCRIBE),TAPEBOX_BIN=$(BUILD)/san/tapebox TAPEBOX_TEST_BIN=$(BUILD)/san nice $(HERE)tests/live.sh,true)
	@$(if $(SCRIBE),TAPEBOX_BIN=$(BUILD)/san/tapebox TAPEBOX_TEST_BIN=$(BUILD)/san nice $(HERE)tests/livepw.sh,true)
	@$(MAKE) -s --no-print-directory -f $(HERE)Makefile BUILD=$(BUILD) check-gui

# the graphical window (gui/): optional, so its checks need PyGObject with GTK 4 (skipped, with a message, when it is
# missing); ruff and mypy --strict run when installed. Part of `make check`.
check-gui:
	@if python3 -c 'import gi; gi.require_version("Gtk","4.0")' 2>/dev/null; then \
	    for t in $(HERE)gui/tests/test_*.py; do nice python3 -I $$t || exit 1; done; \
	    if command -v ruff >/dev/null; then ruff check --config $(HERE)gui/pyproject.toml $(HERE)gui || exit 1; \
	    else echo "tapebox: ruff is not installed, the graphical window's lint is skipped"; fi; \
	    if command -v mypy >/dev/null; then (cd $(HERE)gui && mypy --cache-dir /dev/null tapeboxgui) || exit 1; \
	    else echo "tapebox: mypy is not installed, the graphical window's type check is skipped"; fi; \
	else echo "tapebox: the graphical window's checks are skipped (PyGObject with GTK 4 is not installed)"; fi

# the graphical window: Python files only, installed as they are (tapebox-gui finds them beside itself)
GUI_FILES := $(patsubst $(HERE)gui/%,%,$(wildcard $(HERE)gui/tapeboxgui/*.py $(HERE)gui/tapeboxgui/themes/*.css))
APP_ID := io.github.comus3.Tapebox
ICON_SIZES := 16 32 48

# System install (packagers): make install PREFIX=/usr DESTDIR="$$pkgdir"
install: all
	install -D -m 755 -t $(DESTDIR)$(PREFIX)/bin $(PROGRAMS:%=$(BUILD)/%) $(HERE)scripts/tapebox-models $(HERE)scripts/tapebox-gui
	for f in $(GUI_FILES); do install -D -m 644 $(HERE)gui/$$f $(DESTDIR)$(PREFIX)/lib/tapebox/gui/$$f || exit 1; done
	install -D -m 644 $(HERE)gui/$(APP_ID).desktop $(DESTDIR)$(PREFIX)/share/applications/$(APP_ID).desktop
	for n in $(ICON_SIZES); do \
	    install -D -m 644 $(HERE)gui/icons/icon_$$n.png $(DESTDIR)$(PREFIX)/share/icons/hicolor/$${n}x$$n/apps/$(APP_ID).png || exit 1; done
	install -D -m 644 $(HERE)LICENSE $(DESTDIR)$(PREFIX)/share/licenses/tapebox/LICENSE
	install -D -m 644 -t $(DESTDIR)$(PREFIX)/share/doc/tapebox $(HERE)README.md
	cp -r $(HERE)examples $(DESTDIR)$(PREFIX)/share/doc/tapebox/

# Everything in one directory of your choice (a home directory install): the programs, tapebox-gui and the
# window's files in DEST/gui (no desktop entry or icon: a home setup has its own).
install-flat: all
	install -D -m 755 -t $(DEST) $(PROGRAMS:%=$(BUILD)/%) $(HERE)scripts/tapebox-models $(HERE)scripts/tapebox-gui
	for f in $(GUI_FILES); do install -D -m 644 $(HERE)gui/$$f $(DEST)/gui/$$f || exit 1; done

clean:
	rm -rf $(BUILD)
