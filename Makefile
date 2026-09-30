.PHONY: all daemon app clean install uninstall test

all: daemon app

daemon:
	@./scripts/build.sh

app:
	@./scripts/build-app.sh

install:
	@./scripts/install.sh

uninstall:
	@./scripts/uninstall.sh

test: daemon
	@ctest --test-dir build/daemon --output-on-failure --timeout 30

clean:
	@echo "Cleaning..."
	@cmake --build build/daemon --target clean
