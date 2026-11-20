# Out-of-core patches in texrecon

Option 3 keeps native-resolution textures by spilling texrecon patch and atlas pixels to the temp directory it already owns. That requires a branch of the mvs-texturing fork ODM already builds, then a one-line SuperBuild pin bump. No Python, MVE, OpenMVS, or NodeODM fork.

Option 3 is the native-resolution fix for the Dakota kill: `texrecon` died inside `generate_texture_patches` ("Generating texture patches / Running…") while every cropped patch stayed resident as a float image plus two masks (14 bytes per patch pixel). The mesh was already done. This plan does not downscale images and does not change the orthophoto.

## Which fork

Branch the fork ODM already compiles, [OpenDroneMap/mvs-texturing](https://github.com/OpenDroneMap/mvs-texturing) at `c5a4d0c9a434553533c6e39d426e349fcfa5f48d` (Ubuntu 24.04 merge, the `GIT_TAG` in [SuperBuild/cmake/External-MvsTexturing.cmake](../SuperBuild/cmake/External-MvsTexturing.cmake)). That pin is what provides `--max_texture_size`, `--nadir_mode`, `--keep_unseen_faces`, and the uint16 image path that [stages/mvstex.py](../stages/mvstex.py) passes today.

Nothing else is forked:

- MVE stays on `OpenDroneMap/mve` tag `356` ([SuperBuild/CMakeLists.txt](../SuperBuild/CMakeLists.txt)). `material_lib.cpp` already writes each atlas with `save_png_file` / `save_tiff_float_file`. Patch files can be a private raw layout inside texrecon.
- OpenMVS TextureMesh is a different texturer (option 6). Leave it unused.
- NodeODM only does `FROM opendronemap/odm:latest`. It picks up the new binary when the ODM image is rebuilt.
- [stages/mvstex.py](../stages/mvstex.py) stays as it is. It already creates `<texturing>/tmp`, wipes it on entry, and texrecon already deletes that directory after the OBJ is saved (`apps/texrecon/texrecon.cpp`). NVM runs do not put undistorted images there, so the directory is free for patch files.

Upstream `nmoehrle/mvs-texturing` is the wrong base. It still hardcodes the atlas cap and does not have the flags this stage sends.

## How it lands in ODM

SuperBuild is the only integration point. Every native dependency, including this one, is an `ExternalProject` clone plus a pinned SHA. `texrecon` is installed to `SuperBuild/install/bin/texrecon`, and [opendm/context.py](../opendm/context.py) already points `mvstex_path` there.

After the mvs-texturing branch exists:

- Set `GIT_TAG` in [SuperBuild/cmake/External-MvsTexturing.cmake](../SuperBuild/cmake/External-MvsTexturing.cmake) to the new commit SHA.
- If the branch cannot be pushed to `OpenDroneMap/mvs-texturing`, also set `GIT_REPOSITORY` to the fork URL. Leave `UPDATE_COMMAND ""` as it is.
- A machine that already has `SuperBuild/src/mvstexturing` will not move to the new SHA on its own, because updates are disabled. Delete that source directory (or run `./configure.sh reinstall`) before reconfiguring. A Docker build is clean: the builder stage runs `bash configure.sh install`, which clones at `GIT_TAG`.
- Rebuild with `./configure.sh install`, or rebuild the ODM image. The Python command line in `mvstex.py` does not grow a new flag. Spill is the default behavior of the new binary.

Disk is the cost that moves off RAM. The spill is about 12 bytes per patch pixel for the float RGB image, then 14 once the two masks exist. On Dakota that is the same hundreds of gigabytes that previously had to fit in RAM, written under `odm_texturing/tmp` (and `odm_25dtexturing/tmp` for the 2.5D mesh). The run needs that much free space next to the output. texrecon should fail with a disk error before it starts retaining patches, rather than falling back to the in-memory vector.

```mermaid
flowchart TD
  mvstex["stages/mvstex.py unchanged"] --> texrecon["texrecon binary"]
  cmake["External-MvsTexturing.cmake GIT_TAG"] --> texrecon
  texrecon --> patches["generate_texture_patches"]
  patches --> tmp["texturing/tmp patch files"]
  tmp --> global["global seam solve, one patch at a time"]
  global --> local["local seam blend, one patch at a time"]
  local --> atlas["one atlas page, then write PNG and drop it"]
  atlas --> obj["OBJ plus MTL"]
```

## C++ work, for a later agent

Base the branch on `c5a4d0c`. ODM builds SuperBuild as Release, so the `assert`s in this code are compiled out of the binary that actually runs. Preserve the seam-leveling math and the view-selection labeling. The acceptance check is a small scene that fits in RAM: textures from this branch against textures from `c5a4d0c`. Keep color accumulation single-threaded per edge so the sparse solve sees the same samples.

Peak to aim for after patch generation: one in-flight patch (plus its `adjust_colors` scratch image) and one atlas page. During generation the existing per-view OpenMP loop may still hold one source photo and that photo's candidates per thread. That working set is what fit on Dakota; the kill was the vector that keeps every view's patches until the end.

### 1. Patch object can drop its pixels

[libs/tex/texture_patch.h](https://github.com/OpenDroneMap/mvs-texturing/blob/c5a4d0c9a434553533c6e39d426e349fcfa5f48d/libs/tex/texture_patch.h) and `texture_patch.cpp`.

- Cache `width` and `height` on the object. `get_width`, `get_height`, and `get_size` currently dereference `image`, and the atlas packer calls them for every patch while deciding page size.
- Add `release_buffers()` and `load_buffers(path)`. Released patches keep `label`, `faces`, `texcoords`, and the cache path.
- The copy constructor and `duplicate()` today deep-copy the float image. They should copy metadata and the path, and leave the pixel buffers empty.
- File layout: one file per patch in the existing `tmp` directory, named by the patch id assigned in the OpenMP critical section. Header plus tightly packed float32 RGB. Write the id under the lock, write the bytes outside it, so a multi-gigabyte write does not hold the lock.
- Constructor currently allocates a 255-filled validity mask and an empty blending mask immediately (the 14 byte/pixel figure). `valid_pixel` treats a null validity mask as "every in-bounds pixel is valid", which is exactly the constructor state. Spill the float image only at creation. `adjust_colors` needs a blending mask: recreate a blank one on load. After `adjust_colors`, and again after local seam leveling, rewrite the file with the float image plus the validity mask. The atlas reads those two buffers and does not read the blending mask. `local_seam_leveling` already calls `release_blending_mask()` at the end of each patch.

`get_pixel_value` stays a pure in-memory read. Callers load a patch, use it, and release it. A hidden load inside `get_pixel_value` will thrash, because global seam leveling currently samples edges in vertex order, not patch order.

### 2. Spill at the end of each view

[libs/tex/generate_texture_patches.cpp](https://github.com/OpenDroneMap/mvs-texturing/blob/c5a4d0c9a434553533c6e39d426e349fcfa5f48d/libs/tex/generate_texture_patches.cpp), inside the per-view loop, after the bounding-box merge and before the patch is reachable from the global vector.

`generate_candidate` loads the view, crops each subgraph to a float image, and pushes it onto a per-view list. The source photo is released after that list is built. The merge then drops candidates whose box sits inside another. Spill the survivors once that merge finishes, then push the shell object onto `texture_patches`. The vector that exists today is what grows without a bound for the rest of the process.

`fill_hole` and the unseen-face patch run after that loop. Send them through the same release helper so later stages can assume every patch is either fully loaded or fully on disk.

Plumb the directory in by setting a path on `Settings` from `tmp_dir` in `apps/texrecon/texrecon.cpp` before `generate_texture_patches`. `Settings` is already passed into patch generation, both seam levelers, and atlas generation.

### 3. Clamp the crop in Release builds

Same function, `generate_candidate`. The projection box is checked only with `assert` (`min_x >= 0`, `max_* < image size`), and that assert is absent in the Release binary ODM ships. The 1-pixel `texture_patch_border` is applied after the check, and `mve::image::crop` already fills out-of-range samples with the magenta border color, so the border itself is fine.

Clamp the projected face box to the image, then expand by the border and crop. Skip the candidate when the clamped box is empty or non-finite, instead of allocating. Reject a crop whose `width * height * channels` cannot be indexed by the `int` pixel API MVE uses (`get_pixel_amount`, `Image::at`). A full Dakota frame is about 60 million pixels and fits. An unclamped projection does not.

### 4. Global seam leveling reads each patch once

[libs/tex/global_seam_leveling.cpp](https://github.com/OpenDroneMap/mvs-texturing/blob/c5a4d0c9a434553533c6e39d426e349fcfa5f48d/libs/tex/global_seam_leveling.cpp).

The solve is a sparse system over vertex/label rows. At `mesh-size` 200,000 that matrix is small and stays in memory. What is expensive is `calculate_difference` → `sample_edge` → `get_pixel_value`, called from the vertex loop, which touches patch pixels in an order that is random relative to patch id.

Split the function into three passes and keep the current equation (`color2 - color1`, weighted by edge length, then the same Eigen CG solve and mean subtraction):

- Build `Gamma` and the vertex/label index as now. No images.
- Enumerate seam edges once, group the projection requests by `texture_patch_id`, load each patch file once, sample, store the accumulated edge colors, release.
- Solve.
- For each patch, load, run `adjust_colors`, write the image and validity mask back, release. `adjust_colors` allocates a second full float image (`iadjust_values`), so this pass is one patch at a time, or a hard cap of a few patches. The current `#pragma omp parallel for` over every patch would reload `max_concurrency` full frames at once.

### 5. Local seam leveling uses the same shape

[libs/tex/local_seam_leveling.cpp](https://github.com/OpenDroneMap/mvs-texturing/blob/c5a4d0c9a434553533c6e39d426e349fcfa5f48d/libs/tex/local_seam_leveling.cpp).

`mean_color_of_edge_point` and the vertex-color loop sample every patch that sees an edge. Gather those samples in one streaming pass over patch files. Then, per patch: load, `duplicate()` the float image (Poisson `blend` needs the pre-blend original), draw the seam strip, `prepare_blending_mask`, `blend`, release the blending mask, write image plus validity, release both float buffers. The duplicate is one extra copy of the current patch, which is the intended peak.

### 6. Atlas pages are written and dropped

Spilling patches is not sufficient on its own. `generate_texture_atlases` keeps every finalized page in `texture_atlases`, `build_model` stores those image pointers on materials, and `MaterialLib::save_to_files` writes them only after every page exists. For JPEG inputs the page is an 8-bit image (`type` comes from `generate_texture_views`), so a 24576 page is about 1.8 GB plus a validity mask of about 0.6 GB, and a 8192 page is about 0.2 GB. The sum of pages is on the order of the byte size of all patches, which on a native-resolution city block is again large enough to be killed.

In [libs/tex/generate_texture_atlases.cpp](https://github.com/OpenDroneMap/mvs-texturing/blob/c5a4d0c9a434553533c6e39d426e349fcfa5f48d/libs/tex/generate_texture_atlases.cpp), [libs/tex/texture_atlas.cpp](https://github.com/OpenDroneMap/mvs-texturing/blob/c5a4d0c9a434553533c6e39d426e349fcfa5f48d/libs/tex/texture_atlas.cpp), and [libs/tex/material_lib.cpp](https://github.com/OpenDroneMap/mvs-texturing/blob/c5a4d0c9a434553533c6e39d426e349fcfa5f48d/libs/tex/material_lib.cpp):

- Sort and pack from cached `get_size()` only. `insert` loads one patch, copies into the current page (`float_to_byte_image` for the ODM photo path), and releases the patch.
- `calculate_texture_size` accumulates `unsigned int total_area`. A native-resolution job wraps that at 2^32 pixels and can then shrink the page until the largest remaining patch no longer fits. The `while` loop finalizes an empty page and retries forever when `insert` accepts nothing, and the `assert(max_width < max_texture_size)` that would have caught it is off in Release. Accumulate in `size_t`. If a page takes zero patches, abort with an error that names the patch size and `max_texture_size`.
- After `finalize()`, write that page with the existing PNG or TIFF saver and drop the image and the validity mask. Keep faces and texcoords, which the OBJ needs. `Material` should carry the written filename. `save_to_files` writes the `.mtl` from those names and skips images that are already on disk.
- Leave `max_texture_size` alone. MVE indexes pixels with `int`, and `24576² × 3` is about 1.81e9, just under 2^31−1. The `× 3` cap in `mvstex.py` (8192 → 24576 when the longest side exceeds 8000) is what lets a 9504-wide Dakota patch fit on a page. Raising the cap further overflows that index. A patch wider than the cap is a hard error, as above.

`tmp` cleanup at the bottom of `texrecon.cpp` already unlinks every file in that directory after the OBJ is written. Patch files go there and are removed with it. Atlas PNGs stay beside the OBJ, where they already do.
