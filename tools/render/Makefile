CFLAGS ?= -O2 -Wall
MOD := ../..
SRC := render.c
SHIM := shim/phosphene.h shim/linux
BUILD := build

# effects.c/warp.c use #include "phosphene.h", which resolves relative to
# their own directory. Stage them next to the shim so the shim wins.
render: $(SRC) $(MOD)/effects.c $(MOD)/warp.c $(SHIM)
	mkdir -p $(BUILD)
	cp $(MOD)/effects.c $(MOD)/warp.c shim/phosphene.h $(BUILD)/
	cp -r shim/linux $(BUILD)/
	$(CC) $(CFLAGS) -I$(BUILD) -o $@ $(SRC) $(BUILD)/effects.c $(BUILD)/warp.c

clean:
	rm -rf render $(BUILD) *.png

.PHONY: clean
