# libcanvas - Data-oriented graphical user interface library for C++

Canvas is a data-oriented library for building graphical user interfaces in
C++.

## Usage

Add the following `depends` value to your `manifest`:

```
depends: libcanvas ^0.1.0
```

Then import the library in your `buildfile`:

```
import libs = libcanvas%lib{canvas}
```

## License

`libcanvas` is licensed under the MIT License. See [LICENSE](LICENSE.md).
