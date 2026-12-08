all: epstein

epstein: epstein.c config.h dynamic_fucking_arrays.h
	gcc epstein.c qrcodegen.c -o epstein -lraylib -lpthread -lm -lGL -lX11 -O3 -Wall -Wextra -DNDEBUG

clean:
	rm -f epstein

run: epstein
	./epstein

install: epstein
	install -Dm 755 epstein /usr/local/bin/epstein

.PHONY: all clean run install
