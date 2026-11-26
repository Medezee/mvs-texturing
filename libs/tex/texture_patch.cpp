/*
 * Copyright (C) 2015, Nils Moehrle
 * TU Darmstadt - Graphics, Capture and Massively Parallel Computing
 * All rights reserved.
 *
 * This software may be modified and distributed under the terms
 * of the BSD 3-Clause license. See the LICENSE.txt file for details.
 */

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <set>

#include <math/functions.h>
#include <mve/image_color.h>
#include <mve/image_tools.h>
#include <mve/mesh_io_ply.h>
#include <util/exception.h>
#include <util/file_system.h>

#include "texture_patch.h"

namespace {

float const sqrt_2 = std::sqrt(2.0f);

std::uint32_t const PATCH_FILE_VERSION = 1;
std::uint32_t const PATCH_FILE_HAS_VALIDITY = 1u;
char const PATCH_FILE_MAGIC[8] = {'M', 'V', 'S', 'P', 'A', 'T', 'C', 'H'};

void
patch_file_error(std::string const & path, std::string const & message) {
    throw util::FileException(path, path + ": " + message);
}

void
write_pod(std::ostream & out, void const * data, std::size_t bytes) {
    out.write(reinterpret_cast<char const *>(data), static_cast<std::streamsize>(bytes));
}

void
read_pod(std::istream & in, void * data, std::size_t bytes, std::string const & path) {
    in.read(reinterpret_cast<char *>(data), static_cast<std::streamsize>(bytes));
    if (static_cast<std::size_t>(in.gcount()) != bytes)
        patch_file_error(path, "unexpected end of patch file");
}

void
raster_bounds(Rect<float> const & aabb, int image_width, int image_height,
    int * min_x, int * min_y, int * max_x, int * max_y) {
    float const lo = -1.0f;
    float const hi_x = static_cast<float>(image_width) + 1.0f;
    float const hi_y = static_cast<float>(image_height) + 1.0f;
    float const clamped_min_x = std::max(lo, std::min(aabb.min_x, hi_x));
    float const clamped_min_y = std::max(lo, std::min(aabb.min_y, hi_y));
    float const clamped_max_x = std::max(lo, std::min(aabb.max_x, hi_x));
    float const clamped_max_y = std::max(lo, std::min(aabb.max_y, hi_y));

    *min_x = std::max(0, static_cast<int>(std::floor(clamped_min_x)) - texture_patch_border);
    *min_y = std::max(0, static_cast<int>(std::floor(clamped_min_y)) - texture_patch_border);
    *max_x = std::min(image_width, static_cast<int>(std::ceil(clamped_max_x)) + texture_patch_border);
    *max_y = std::min(image_height, static_cast<int>(std::ceil(clamped_max_y)) + texture_patch_border);
}

int
triangle_coverage(Tri const & tri, float area,
    math::Vec2f const & v1, math::Vec2f const & v2, math::Vec2f const & v3,
    int x, int y, math::Vec3f * bcoords) {
    *bcoords = tri.get_barycentric_coords(x, y);
    if (bcoords->minimum() >= 0.0f)
        return 255;

    float ha = 2.0f * -(*bcoords)[0] * area / (v2 - v3).norm();
    float hb = 2.0f * -(*bcoords)[1] * area / (v1 - v3).norm();
    float hc = 2.0f * -(*bcoords)[2] * area / (v1 - v2).norm();
    if (ha > sqrt_2 || hb > sqrt_2 || hc > sqrt_2)
        return 0;
    return 64;
}

}

TexturePatch::TexturePatch(int _label, std::vector<std::size_t> const & _faces,
    std::vector<math::Vec2f>  const & _texcoords, mve::FloatImage::Ptr _image)
    : label(_label), faces(_faces), texcoords(_texcoords),
      width(_image->width()), height(_image->height()), image(_image) {
}

TexturePatch::TexturePatch(TexturePatch const & texture_patch) {
    label = texture_patch.label;
    faces = std::vector<std::size_t>(texture_patch.faces);
    texcoords = std::vector<math::Vec2f>(texture_patch.texcoords);
    width = texture_patch.width;
    height = texture_patch.height;
    storage_path = texture_patch.storage_path;
}

void
TexturePatch::load_buffers(void) {
    if (image != NULL)
        return;
    if (storage_path.empty())
        throw util::Exception("Texture patch has no storage path");

    std::ifstream in(storage_path.c_str(), std::ios::binary);
    if (!in.good())
        patch_file_error(storage_path, errno != 0 ? std::strerror(errno) : "cannot open patch file");

    char magic[8];
    read_pod(in, magic, 8, storage_path);
    if (std::memcmp(magic, PATCH_FILE_MAGIC, 8) != 0)
        patch_file_error(storage_path, "not a texture patch file");

    std::uint32_t version = 0;
    std::int32_t file_width = 0;
    std::int32_t file_height = 0;
    std::uint32_t channels = 0;
    std::uint32_t flags = 0;
    read_pod(in, &version, sizeof(version), storage_path);
    read_pod(in, &file_width, sizeof(file_width), storage_path);
    read_pod(in, &file_height, sizeof(file_height), storage_path);
    read_pod(in, &channels, sizeof(channels), storage_path);
    read_pod(in, &flags, sizeof(flags), storage_path);

    if (version != PATCH_FILE_VERSION || channels != 3 || (flags & ~PATCH_FILE_HAS_VALIDITY) != 0)
        patch_file_error(storage_path, "unsupported texture patch file");
    if (file_width != width || file_height != height)
        patch_file_error(storage_path, "texture patch dimensions do not match");

    image = mve::FloatImage::create(width, height, 3);
    std::size_t const image_bytes = image->get_byte_size();
    read_pod(in, image->get_byte_pointer(), image_bytes, storage_path);

    if ((flags & PATCH_FILE_HAS_VALIDITY) != 0) {
        validity_mask = mve::ByteImage::create(width, height, 1);
        read_pod(in, validity_mask->get_byte_pointer(), validity_mask->get_byte_size(), storage_path);
    }

    blending_mask = mve::ByteImage::create(width, height, 1);
    blending_mask->fill(0);
}

void
TexturePatch::save_buffers(void) {
    if (storage_path.empty())
        throw util::Exception("Texture patch has no storage path");
    if (image == NULL)
        throw util::Exception("Texture patch image is not loaded");

    std::ofstream out(storage_path.c_str(), std::ios::binary | std::ios::trunc);
    if (!out.good()) {
        int const error = errno;
        util::fs::unlink(storage_path.c_str());
        patch_file_error(storage_path, error != 0 ? std::strerror(error) : "cannot open patch file");
    }

    std::uint32_t const version = PATCH_FILE_VERSION;
    std::int32_t const file_width = width;
    std::int32_t const file_height = height;
    std::uint32_t const channels = 3;
    std::uint32_t const flags = validity_mask != NULL ? PATCH_FILE_HAS_VALIDITY : 0u;
    write_pod(out, PATCH_FILE_MAGIC, 8);
    write_pod(out, &version, sizeof(version));
    write_pod(out, &file_width, sizeof(file_width));
    write_pod(out, &file_height, sizeof(file_height));
    write_pod(out, &channels, sizeof(channels));
    write_pod(out, &flags, sizeof(flags));
    write_pod(out, image->get_byte_pointer(), image->get_byte_size());
    if (validity_mask != NULL)
        write_pod(out, validity_mask->get_byte_pointer(), validity_mask->get_byte_size());

    out.close();
    if (out.fail()) {
        int const error = errno;
        util::fs::unlink(storage_path.c_str());
        patch_file_error(storage_path, error != 0 ? std::strerror(error) : "short write");
    }
}

void
TexturePatch::release_buffers(void) {
    image.reset();
    validity_mask.reset();
    blending_mask.reset();
}

void
TexturePatch::rebuild_blending_mask(void) {
    /* Poisson uses 0 / 64 / 128 / 255, and the file does not store this mask.
     * Validity after adjust_colors is 255 for both the interior and the sqrt(2) ring,
     * so the ring has to be stamped again from the triangles. */
    if (blending_mask == NULL)
        throw util::Exception("Texture patch blending mask is not allocated");

    blending_mask->fill(0);
    mve::ByteImage::Ptr visited = mve::ByteImage::create(get_width(), get_height(), 1);
    visited->fill(0);

    for (std::size_t i = 0; i < texcoords.size(); i += 3) {
        math::Vec2f v1 = texcoords[i];
        math::Vec2f v2 = texcoords[i + 1];
        math::Vec2f v3 = texcoords[i + 2];
        Tri tri(v1, v2, v3);

        float area = tri.get_area();
        if (area < std::numeric_limits<float>::epsilon()) continue;

        Rect<float> aabb = tri.get_aabb();
        int min_x = 0;
        int min_y = 0;
        int max_x = 0;
        int max_y = 0;
        raster_bounds(aabb, get_width(), get_height(), &min_x, &min_y, &max_x, &max_y);

        for (int y = min_y; y < max_y; ++y) {
            for (int x = min_x; x < max_x; ++x) {
                math::Vec3f bcoords;
                int const coverage = triangle_coverage(tri, area, v1, v2, v3, x, y, &bcoords);
                if (coverage == 0)
                    continue;
                if (coverage == 64 && visited->at(x, y, 0) == 255)
                    continue;
                blending_mask->at(x, y, 0) = static_cast<uint8_t>(coverage);
                visited->at(x, y, 0) = 255;
            }
        }
    }
}

void
TexturePatch::adjust_colors(std::vector<math::Vec3f> const & adjust_values) {
    if (blending_mask == NULL)
        throw util::Exception("Texture patch blending mask is not allocated");
    if (image == NULL)
        throw util::Exception("Texture patch image is not loaded");
    if (validity_mask == NULL)
        validity_mask = mve::ByteImage::create(get_width(), get_height(), 1);

    validity_mask->fill(0);

    mve::FloatImage::Ptr iadjust_values = mve::FloatImage::create(get_width(), get_height(), 3);
    for (std::size_t i = 0; i < texcoords.size(); i += 3) {
        math::Vec2f v1 = texcoords[i];
        math::Vec2f v2 = texcoords[i + 1];
        math::Vec2f v3 = texcoords[i + 2];

        Tri tri(v1, v2, v3);

        float area = tri.get_area();
        if (area < std::numeric_limits<float>::epsilon()) continue;

        Rect<float> aabb = tri.get_aabb();
        int min_x = 0;
        int min_y = 0;
        int max_x = 0;
        int max_y = 0;
        raster_bounds(aabb, get_width(), get_height(), &min_x, &min_y, &max_x, &max_y);
        assert(0 <= min_x && max_x <= get_width());
        assert(0 <= min_y && max_y <= get_height());

        for (int y = min_y; y < max_y; ++y) {
            for (int x = min_x; x < max_x; ++x) {
                math::Vec3f bcoords;
                int const coverage = triangle_coverage(tri, area, v1, v2, v3, x, y, &bcoords);
                if (coverage == 0)
                    continue;
                if (coverage == 64 && validity_mask->at(x, y, 0) == 255)
                    continue;

                assert(coverage != 255 || (x != 0 && y != 0));
                for (int c = 0; c < 3; ++c) {
                    iadjust_values->at(x, y, c) = math::interpolate(
                        adjust_values[i][c], adjust_values[i + 1][c], adjust_values[i + 2][c],
                        bcoords[0], bcoords[1], bcoords[2]);
                }
                validity_mask->at(x, y, 0) = 255;
                blending_mask->at(x, y, 0) = static_cast<uint8_t>(coverage);
            }
        }
    }

    for (int i = 0; i < image->get_pixel_amount(); ++i) {
        if (validity_mask->at(i, 0) != 0){
            for (int c = 0; c < 3; ++c) {
                image->at(i, c) += iadjust_values->at(i, c);
            }
        } else {
            math::Vec3f color(0.0f, 0.0f, 0.0f);
            //DEBUG math::Vec3f color(1.0f, 0.0f, 1.0f);
            std::copy(color.begin(), color.end(), &image->at(i, 0));
        }
    }
}

bool TexturePatch::valid_pixel(math::Vec2f pixel) const {
    float x = pixel[0];
    float y = pixel[1];

    float const height = static_cast<float>(get_height());
    float const width = static_cast<float>(get_width());

    bool valid = (0.0f <= x && x < width && 0.0f <= y && y < height);
    if (valid && validity_mask != NULL){
        /* Only pixel which can be correctly interpolated are valid. */
        float cx = std::max(0.0f, std::min(width - 1.0f, x));
        float cy = std::max(0.0f, std::min(height - 1.0f, y));
        int const floor_x = static_cast<int>(cx);
        int const floor_y = static_cast<int>(cy);
        int const floor_xp1 = std::min(floor_x + 1, get_width() - 1);
        int const floor_yp1 = std::min(floor_y + 1, get_height() - 1);

        float const w1 = cx - static_cast<float>(floor_x);
        float const w0 = 1.0f - w1;
        float const w3 = cy - static_cast<float>(floor_y);
        float const w2 = 1.0f - w3;

        valid = (w0 * w2 == 0.0f || validity_mask->at(floor_x, floor_y, 0) == 255) &&
                (w1 * w2 == 0.0f || validity_mask->at(floor_xp1, floor_y, 0) == 255) &&
                (w0 * w3 == 0.0f || validity_mask->at(floor_x, floor_yp1, 0) == 255) &&
                (w1 * w3 == 0.0f || validity_mask->at(floor_xp1, floor_yp1, 0) == 255);
    }

    return valid;
}

bool
TexturePatch::valid_pixel(math::Vec2i pixel) const {
    int const x = pixel[0];
    int const y = pixel[1];

    bool valid = (0 <= x && x < get_width() && 0 <= y && y < get_height());
    if (valid && validity_mask != NULL) {
        valid = validity_mask->at(x, y, 0) == 255;
    }

    return valid;
}

math::Vec3f
TexturePatch::get_pixel_value(math::Vec2f pixel) const {
    if (image == NULL)
        throw util::Exception("Texture patch image is not loaded");
    assert(valid_pixel(pixel));

    math::Vec3f color;
    image->linear_at(pixel[0], pixel[1], *color);
    return color;
}

void
TexturePatch::set_pixel_value(math::Vec2i pixel, math::Vec3f color) {
    assert(blending_mask != NULL);
    assert(valid_pixel(pixel));

    std::copy(color.begin(), color.end(), &image->at(pixel[0], pixel[1], 0));
    blending_mask->at(pixel[0], pixel[1], 0) = 128;
}

void
TexturePatch::blend(mve::FloatImage::ConstPtr orig) {
    poisson_blend(orig, blending_mask, image, 1.0f);

    /* Invalidate all pixels outside the boundary. */
    for (int y = 0; y < blending_mask->height(); ++y) {
        for (int x = 0; x < blending_mask->width(); ++x) {
            if (blending_mask->at(x, y, 0) == 64) {
                validity_mask->at(x, y, 0) = 0;
            }
        }
    }
}

typedef std::vector<std::pair<int, int> > PixelVector;
typedef std::set<std::pair<int, int> > PixelSet;

void
TexturePatch::prepare_blending_mask(std::size_t strip_width){
    int const width = blending_mask->width();
    int const height = blending_mask->height();

    /* Calculate the set of valid pixels at the border of texture patch. */
    PixelSet valid_border_pixels;
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            if (validity_mask->at(x, y, 0) == 0) continue;

            /* Valid border pixels need no invalid neighbours. */
            if (x == 0 || x == width - 1 || y == 0 || y == height - 1) {
                valid_border_pixels.insert(std::pair<int, int>(x, y));
                continue;
            }

            /* Check the direct neighbourhood of all invalid pixels. */
            for (int j = -1; j <= 1; ++j) {
                for (int i = -1; i <= 1; ++i) {
                    int nx = x + i;
                    int ny = y + j;
                    /* If the valid pixel has a invalid neighbour: */
                    if (validity_mask->at(nx, ny, 0) == 0) {
                        /* Add the pixel to the set of valid border pixels. */
                        valid_border_pixels.insert(std::pair<int, int>(x, y));
                    }
                }
            }
        }
    }

    mve::ByteImage::Ptr inner_pixel = validity_mask->duplicate();

    /* Iteratively erode all border pixels. */
    for (std::size_t i = 0; i < strip_width; ++i) {
        PixelVector new_invalid_pixels(valid_border_pixels.begin(), valid_border_pixels.end());
        PixelVector::iterator it;
        valid_border_pixels.clear();

        /* Mark the new invalid pixels invalid in the validity mask. */
        for (it = new_invalid_pixels.begin(); it != new_invalid_pixels.end(); ++it) {
             int x = it->first;
             int y = it->second;

             inner_pixel->at(x, y, 0) = 0;
        }

        /* Calculate the set of valid pixels at the border of the valid area. */
        for (it = new_invalid_pixels.begin(); it != new_invalid_pixels.end(); ++it) {
             int x = it->first;
             int y = it->second;

             for (int j = -1; j <= 1; j++){
                 for (int i = -1; i <= 1; i++){
                     int nx = x + i;
                     int ny = y + j;
                     if (0 <= nx && nx < width &&
                         0 <= ny && ny < height &&
                         inner_pixel->at(nx, ny, 0) == 255) {

                         valid_border_pixels.insert(std::pair<int, int>(nx, ny));
                     }
                 }
             }
        }
    }

    /* Sanitize blending mask. */
    for (int y = 1; y < height - 1; ++y) {
        for (int x = 1; x < width - 1; ++x) {
            if (blending_mask->at(x, y, 0) == 128)  {
                uint8_t n[] = {blending_mask->at(x - 1, y, 0),
                    blending_mask->at(x + 1, y, 0),
                    blending_mask->at(x, y - 1, 0),
                    blending_mask->at(x, y + 1, 0)
                };
                bool valid = true;
                for (uint8_t v : n) {
                    if (v == 255) continue;
                    valid = false;
                }
                if (valid) blending_mask->at(x, y, 0) = 255;
            }
        }
    }

    /* Mark all remaining pixels invalid in the blending_mask. */
    for (int i = 0; i < inner_pixel->get_pixel_amount(); ++i) {
        if (inner_pixel->at(i) == 255) blending_mask->at(i) = 0;
    }

    /* Mark all border pixels. */
    PixelSet::iterator it;
    for (it = valid_border_pixels.begin(); it != valid_border_pixels.end(); ++it) {
         int x = it->first;
         int y = it->second;

         blending_mask->at(x, y, 0) = 128;
    }
}
