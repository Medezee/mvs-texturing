# Out-of-core texture patches

`texrecon` spills texture-patch pixels and finished atlas pages to disk. The
command line is unchanged. View selection and the seam-leveling equations are
unchanged.

## What stays in memory

During patch generation each thread still holds one source photo and that
photo's candidate patches. After a view's candidates are merged, each survivor
is written to `tmp` and its pixels are released. From then on a thread holds a
patch only while it is sampling, adjusting, or blending that patch.

`--num_threads` is the cap. OpenDroneMap passes `max_concurrency` here. Each of
those threads can hold one patch plus the scratch image `adjust_colors` or the
Poisson blend allocates. A photo-sized patch is about 0.7 GB of float RGB and
about 1.5 GB with the scratch image. `--num_threads=1` runs the same loops on
one thread.

Atlas packing keeps one page. The rectangle bin is ordered, so inserts are
serial: load one patch, copy it into the page, release it. The page is written
and dropped before the next page is allocated. `max_texture_size` is unchanged,
because a page is indexed with a signed 32-bit pixel count and `24576² × 3`
is just under that limit.

## Patch files

One file per patch, `tmp/patch-<id>.bin`. `<id>` is the patch's index. The
write happens outside the lock that assigns the index.

The file is private to this process. Multi-byte values are host endian, which
is little-endian on the machines that run this binary. It is not an
interchange format.

| Offset | Type | Meaning |
| --- | --- | --- |
| 0 | 8 bytes | `MVSPATCH` |
| 8 | uint32 | version `1` |
| 12 | int32 | width |
| 16 | int32 | height |
| 20 | uint32 | channels `3` |
| 24 | uint32 | flags, bit 0 = validity mask follows |

Then tightly packed float32 RGB, pixel-major and interleaved, the same order
as `mve::FloatImage`. When bit 0 is set, a `uint8` validity mask of
`width × height` bytes follows. A missing validity mask means every in-bounds
pixel is valid. That is the file written at creation.

`adjust_colors` builds the validity mask. The file is rewritten with the mask
after global adjustment and again after local seam leveling. The blending mask
is not stored. Poisson blending treats 0 as outside the solve, 64 and 128 as
boundary values, and 255 as interior. Local seam leveling allocates a
zero-filled blending mask and stamps 255/64 from the same triangle test
`adjust_colors` uses, then draws the seam (128) on top.

## Atlas files

Each page is written with the existing PNG or TIFF saver as soon as it is
finalized, using the same names as before:
`<prefix>_materialNNNN_map_Kd.png` (or `.tif` for float and uint16). The `.mtl`
records those names and does not write the image again. Grayscale inputs are
reduced to the first channel before the write.

## Failures

A short write throws, deletes that partial file, and does not keep the pixels
in memory as a fallback. The message includes the path. The rest of `tmp/` is
left in place, same as a crash. The next OpenDroneMap attempt deletes `tmp`
itself.

A patch whose width or height exceeds `max_texture_size`, or a page that
accepts no patches, throws before the OBJ is written. The message names the
patch size and `max_texture_size`. A crop whose `width × height × 3` does not
fit in the signed 32-bit pixel index throws the same way. An empty or
non-finite projection is skipped, so those faces are absent from the OBJ.

`texrecon` prints `Texturing failed:` and exits non-zero. OpenDroneMap keeps
going only when `odm_textured_model_geo.obj` already exists, so these failures
stop the stage.

## OpenDroneMap

`ODMMvsTexStage` is the caller. It does not grow a new flag. A typical command
is:

```text
texrecon <nvm> <mesh.ply> <texturing>/odm_textured_model_geo
  -d gmi -o gauss_clamping -t none
  --no_intermediate_results
  --num_threads=<max_concurrency> --max_texture_size=8192
```

The 2.5D run adds `--nadir_mode`. Tone mapping is `none`, so the gamma path in
the atlas packer is not used. Local seam leveling always runs.

ODM creates `odm_texturing/tmp` and `odm_texturing_25d/tmp`, and writes
`tmp/.keep` so the directory still exists when texrecon finishes. Patch files
share that directory. NVM input does not put images there. The existing cleanup
unlinks every file in `tmp`, including `.keep` and the patch files, after the
OBJ is saved. Atlas images stay beside the OBJ.
