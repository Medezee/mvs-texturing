# Out-of-core texturing

`texrecon` used to keep every cropped texture patch, and then every finished atlas page, in RAM. A patch is a float RGB image plus two masks, about 14 bytes per pixel. On a native-resolution city block that is hundreds of gigabytes, and the process was killed during "Generating texture patches" after the mesh was already done.

This branch writes those pixels to disk and loads them back one patch at a time. Images stay at native resolution. The orthophoto, the view selection, and the seam-leveling equations are unchanged. The command line is unchanged: spill is the default, and OpenDroneMap does not pass a new flag.

Branch `out-of-core-texturing` (`e1251bd`), based on the OpenDroneMap pin `c5a4d0c`. The file layout is in [out-of-core-patches.md](out-of-core-patches.md).

## How a run works

View selection still runs entirely in memory. That part already fit. The change starts once patches exist.

```mermaid
flowchart TD
  views["View selection, in memory"] --> gen["Generate patches, one photo per thread"]
  gen --> tmp["Write each survivor to tmp and drop its pixels"]
  tmp --> global["Global seam leveling: load, sample, release, then solve"]
  global --> local["Local seam leveling: load, blend, write back, release"]
  local --> atlas["Pack one atlas page, write PNG or TIFF, drop the page"]
  atlas --> obj["OBJ and MTL"]
```

1. **Patch generation.** Each thread holds one source photo and that photo's candidate crops. After overlapping candidates are merged, each survivor is written to `tmp/patch-<id>.bin` and its pixels are released. What stays in the list is the label, the faces, the texture coordinates, the width and height, and the file path.
2. **Global seam leveling.** The sparse color system is small and stays in memory. Seam colors are sampled by loading each patch file once, then the patch is released. After the solve, each patch is loaded again, adjusted, written back with its validity mask, and released.
3. **Local seam leveling.** Same shape. Samples are gathered one patch file at a time. The Poisson blend then runs per patch and needs one extra copy of that patch, which is the memory peak of this stage.
4. **Atlas.** Packing uses the cached width and height only. One patch is loaded, copied into the current page, and released. When the page is full it is written with the existing PNG or TIFF saver and dropped before the next page is allocated. The `.mtl` records the filename and does not write the image again.
5. **Cleanup.** After the OBJ is saved, every file in `tmp` is deleted, including the patch files. Atlas images stay beside the OBJ, under the same names as before.

`--num_threads` is how many patches may be loaded at once. OpenDroneMap passes `max_concurrency`. Atlas packing stays serial: one page, one patch inserted at a time.

## What moved, and what did not

Disk takes the place of the old patch vector. The spill is about 12 bytes per patch pixel for the float RGB image, and about 14 once the validity mask is stored. OpenDroneMap already creates `odm_texturing/tmp` and `odm_texturing_25d/tmp` and deletes them on the next attempt. The run needs that much free space next to the output.

A short write throws, names the path, and does not keep the pixels in memory as a fallback. `texrecon` prints `Texturing failed:` and exits non-zero, which stops the OpenDroneMap stage.

Two checks that used to be `assert`s now run in the Release binary OpenDroneMap ships:

- A projected crop is clamped to the photo. An empty or non-finite box is skipped, so those faces are absent from the OBJ.
- A patch wider than `max_texture_size`, or a page that accepts no patches, is an error. The cap itself is unchanged. A page is indexed with a signed 32-bit pixel count, and `24576² × 3` is just under that limit.

## OpenDroneMap

The Python stage is unchanged. A typical command is still:

```text
texrecon <nvm> <mesh.ply> <texturing>/odm_textured_model_geo
  -d gmi -o gauss_clamping -t none
  --no_intermediate_results
  --num_threads=<max_concurrency> --max_texture_size=8192
```

The 2.5D run adds `--nadir_mode`. Tone mapping is `none`, so the gamma path in the atlas packer is not used. Local seam leveling always runs.

SuperBuild still pins `OpenDroneMap/mvs-texturing` at `c5a4d0c` (`SuperBuild/cmake/External-MvsTexturing.cmake`). To build this binary, point `GIT_REPOSITORY` at this fork and `GIT_TAG` at `e1251bd`. A machine that already has `SuperBuild/src/mvstexturing` will not move, because updates are disabled: delete that directory before reconfiguring. A Docker build clones `GIT_TAG` cleanly. NodeODM picks the new binary up when the ODM image is rebuilt.
