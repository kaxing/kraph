# kraph

Minimal C11 terminal image viewer under 200 KB that follows the [Kitty graphics protocol](https://sw.kovidgoyal.net/kitty/graphics-protocol/).

## Build & Install

```sh
make build
make install
```

Installs to `~/bin/kraph` (`PREFIX=$HOME`). Requires `libwebp` at build time.

## Usage

```sh
kraph [-c cols] [-r rows] [-v] [-h] [file ...]
```

- `-c COLS`: target width in terminal columns
- `-r ROWS`: target height in terminal rows
- `-v`: print version
- `-h`: show help

Reads from `stdin` when no files are given, or when `-` is passed.

## Formats

PNG, JPEG, animated GIF (plays once), BMP, TGA, ICO, baseline TIFF (8/16-bit), SVG, WebP.

## License

[0BSD](LICENSE).

Vendored headers in `vendor/` keep their original licenses: [`stb_image.h`](https://github.com/nothings/stb) (MIT / Public Domain) and [`nanosvg`](https://github.com/memononen/nanosvg) (zlib).
