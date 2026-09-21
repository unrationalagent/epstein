all: epstein

epstein: epstein.c config.h dynamic_fucking_arrays.h
	gcc epstein.c -o epstein -lraylib -lpthread -lm -lGL -lX11

clean:
	rm -f epstein

run: epstein
	./epstein

.PHONY: all clean run
