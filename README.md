# gsplat
This filter draws 3D Gaussian splats, the captures of real places and objects, as a picture of 1024 x 768 pixels: SPZ (versions 1 to 4), .splat, and PLY, as the original code writes it or packed by PlayCanvas. The point of view is fixed: on the bulk of the splats, from the front, to the right and above.

A capture is made of hundreds of thousands of coloured, half-transparent
ellipsoids. They are projected and blended in software, without a GPU, as in
"3D Gaussian Splatting for Real-Time Radiance Field Rendering" (Kerbl et al., 2023).

## What is read

| | Read | Not read |
|---|---|---|
| SPZ | versions 1 to 3 (gzip) and 4 (zstd), and the extension that names the axes | the other extensions, skipped |
| .splat | records of 32 bytes | |
| PLY | binary, little-endian, 32-bit numbers: the original layout, `opacity_linear`, and PlayCanvas's packed layout | text and big-endian files |
| Colours | spherical harmonics up to degree 4 | |
| Others | | .ksplat, SOG, LCC, splats in glTF |

- **A PLY is recognised by its header**, not by its extension: a PLY of triangles or
  of plain points is left to other filters. Name both filters on the page if you
  do not know which kind of PLY will come.
- **The top** is +y in SPZ, unless the file names other axes, and -y in .splat and
  PLY, which is what training gives. A file made otherwise comes out upside down.
  The axes follow their names (`RFD`: right, front, down); Niantic's library, as of
  December 2026, exchanges LFD with LBU, and RFD with RBU.
- **An opacity beyond 1**, which PlayCanvas's tools write when they thin a scene, is
  taken as 1.
- **The point of view** cannot be chosen. It aims at the median of the splats, from
  three times their median distance, with a vertical field of 45 degrees.
- **Memory**: besides the file, about 100 bytes per splat with harmonics of degree 3,
  240 from a plain PLY. A scene of 930,000 splats takes about 4 seconds in a browser.

## Checks

- Every splat of Niantic's two samples (1.7 million) was compared with what Niantic's
  own library reads, for versions 2, 3 and 4: same positions and harmonics, and the
  rest equal to the rounding of 32-bit numbers. No version 1 file was found to check
  against.
- The pictures were compared with those of splat-transform 3.13.1 (PlayCanvas), which
  draws on a GPU, from the same point of view: 59 to 65 dB, 55 dB for .splat.
- 32,000 damaged files were read under AddressSanitizer without a fault.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute gsplat_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
