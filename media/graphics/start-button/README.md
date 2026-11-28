The Start button shows the TimeOS clock as a one-color line drawing.
`timeos-start-color.svg` is the normal state, `timeos-start-hover.svg` the hot state, and
`timeos-start-pressed.svg` is used while the button is clicked or the menu is open.

`default.png`, `hover.png` and `pressed.png` are the transparent 640 x 640 images Explorer's
WIC renderer loads. Every state uses the same `-4 -4 40 40` canvas around the 32-unit
logo, so the clock keeps its position and scale when the state changes. Explorer keeps its
36-pixel image size, DPI scaling and button margins. Disabled and keyboard-focused buttons
reuse the normal image.

The SVGs and PNGs are generated with the other TimeOS icons:

```sh
media/graphics/branding/make-icons.py
```

It needs Python 3 with Pillow, `rsvg-convert` and the Roboto Bold font. Normal builds use
the checked-in files.
