.DEFAULT_GOAL := all
PROFILE ?= dev
export PROFILE
export CONFIRM SERVICE
.PHONY: all daemon app voz package test test-build test-app test-gui test-speech test-launchd run debug install reinstall uninstall purge clean reset-dev reset-permissions diagnose resolve

all: package
package: daemon app voz
	@python3 scripts/build-macos.py package --profile "$(PROFILE)"
daemon:
	@python3 scripts/build-macos.py daemon --profile "$(PROFILE)"
app:
	@python3 scripts/build-macos.py app --profile "$(PROFILE)"
voz:
	@python3 scripts/build-macos.py voz --profile "$(PROFILE)"
resolve:
	@./scripts/resolve-voz.sh
test: all
	@python3 scripts/test-workflow.py --profile "$(PROFILE)"
test-app: daemon
	@./scripts/test-app.sh
test-build:
	@python3 scripts/test-build.py
test-gui: all
	@python3 scripts/test-workflow.py --profile "$(PROFILE)" --gui
test-speech: all
	@python3 scripts/test-workflow.py --profile "$(PROFILE)" --speech
test-launchd: all
	@python3 scripts/test-workflow.py --profile "$(PROFILE)" --launchd
run: all
	@python3 scripts/lifecycle.py run --profile "$(PROFILE)"
debug: all
	@python3 scripts/lifecycle.py debug --profile "$(PROFILE)" --component "$(or $(COMPONENT),app)"
install reinstall:
	@echo "Installation is paused. Use make all and make run from this project."
	@exit 1
uninstall purge clean reset-dev reset-permissions diagnose:
	@python3 scripts/lifecycle.py $@ --profile "$(PROFILE)"
