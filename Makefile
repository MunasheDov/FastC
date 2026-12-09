.PHONY: build app host check release run test clean

ODIN ?= odin
COLLECTIONS := -collection:deps=vendor
DEFINES := -define:KARL2D_AUDIO_BACKEND=nil

# Fast daily build: builds host once (if missing) and always rebuilds the reloadable app DLL.
build: infoapp app

infoapp:
	$(ODIN) build src $(COLLECTIONS) $(DEFINES) -o:none -out:infoapp

host:
	$(ODIN) build src $(COLLECTIONS) $(DEFINES) -o:none -out:infoapp

app:
	$(ODIN) build src/ui $(COLLECTIONS) -build-mode:shared -o:none -out:libinfoapp_app.so.tmp
	mv -f libinfoapp_app.so.tmp libinfoapp_app.so

check:
	$(ODIN) check src/ui $(COLLECTIONS) -no-entry-point
	$(ODIN) check src $(COLLECTIONS) $(DEFINES)

release:
	$(ODIN) build src $(COLLECTIONS) $(DEFINES) -o:speed -out:infoapp
	$(ODIN) build src/ui $(COLLECTIONS) -build-mode:shared -o:speed -out:libinfoapp_app.so

run: build
	./infoapp

test:
	$(ODIN) test src/sysinfo $(COLLECTIONS) -o:none

clean:
	rm -f infoapp libinfoapp_app.so
