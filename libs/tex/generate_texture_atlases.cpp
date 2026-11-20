/*
 * Copyright (C) 2015, Nils Moehrle
 * TU Darmstadt - Graphics, Capture and Massively Parallel Computing
 * All rights reserved.
 *
 * This software may be modified and distributed under the terms
 * of the BSD 3-Clause license. See the LICENSE.txt file for details.
 */

#include <list>
#include <iostream>
#include <fstream>
#include <sstream>

#include <util/exception.h>
#include <util/strings.h>
#include <util/timer.h>
#include <mve/image_tools.h>

#include "defines.h"
#include "settings.h"
#include "histogram.h"
#include "texture_patch.h"
#include "texture_atlas.h"
#include "material_lib.h"

#define PREF_TEXTURE_SIZE (4 * 1024)
#define MIN_TEXTURE_SIZE (256)

TEX_NAMESPACE_BEGIN

/**
  * Heuristic to calculate an appropriate texture atlas size.
  * @warning asserts that no texture patch exceeds the dimensions
  * of the maximal possible texture atlas size.
  */
unsigned int
calculate_texture_size(std::list<TexturePatch::Ptr> const & texture_patches, Settings const & settings) {
    unsigned int size = settings.max_texture_size;

    while (true) {
        std::size_t total_area = 0;
        unsigned int max_width = 0;
        unsigned int max_height = 0;
        unsigned int padding = size >> 7;

        for (TexturePatch::Ptr const & texture_patch : texture_patches) {
            unsigned int width = texture_patch->get_width() + 2 * padding;
            unsigned int height = texture_patch->get_height() + 2 * padding;

            max_width = std::max(max_width, width);
            max_height = std::max(max_height, height);

            std::size_t const area = std::size_t(width) * std::size_t(height);
            std::size_t const waste = area - static_cast<std::size_t>(texture_patch->get_size());

            /* Only consider patches where the information dominates padding. */
            if (static_cast<double>(waste) / texture_patch->get_size() > 1.0) {
                /* Since the patches are sorted by size we can assume that only
                 * few further patches will contribute to the size and break. */
                break;
            }

            total_area += area;
        }

        assert(max_width < settings.max_texture_size);
        assert(max_height < settings.max_texture_size);
        if (size > PREF_TEXTURE_SIZE &&
            max_width < PREF_TEXTURE_SIZE &&
            max_height < PREF_TEXTURE_SIZE &&
            total_area / (std::size_t(PREF_TEXTURE_SIZE) * PREF_TEXTURE_SIZE) < 8) {
            size = PREF_TEXTURE_SIZE;
            continue;
        }

        if (size <= MIN_TEXTURE_SIZE) {
            return MIN_TEXTURE_SIZE;
        }

        if (max_height < size / 2 && max_width < size / 2 &&
            static_cast<double>(total_area) / (std::size_t(size) * size) < 0.2) {
            size = size / 2;
            continue;
        }

        return size;
    }
}

bool comp(TexturePatch::Ptr first, TexturePatch::Ptr second) {
    return first->get_size() > second->get_size();
}

void
patch_does_not_fit(TexturePatch::ConstPtr texture_patch, int max_texture_size) {
    std::stringstream message;
    message << "Texture patch (" << texture_patch->get_width() << "x"
        << texture_patch->get_height() << ") does not fit into an atlas of max texture size "
        << max_texture_size;
    throw util::Exception(message.str());
}

void
generate_texture_atlases(std::vector<TexturePatch::Ptr> * orig_texture_patches,
    Settings const & settings, std::vector<TextureAtlas::Ptr> * texture_atlases,
    mve::ImageType type, bool grayscale, std::string const & out_prefix) {

    std::list<TexturePatch::Ptr> texture_patches;

    while (!orig_texture_patches->empty()) {
        TexturePatch::Ptr texture_patch = orig_texture_patches->back();
        orig_texture_patches->pop_back();
        texture_patches.push_back(texture_patch);
    }

    std::cout << "\tSorting texture patches... " << std::flush;
    /* Improve the bin-packing algorithm efficiency by sorting texture patches
     * in descending order of size. */
    texture_patches.sort(comp);
    std::cout << "done." << std::endl;

    for (TexturePatch::Ptr const & texture_patch : texture_patches) {
        if (texture_patch->get_width() > settings.max_texture_size
            || texture_patch->get_height() > settings.max_texture_size) {
            patch_does_not_fit(texture_patch, settings.max_texture_size);
        }
    }

    bool const gamma = settings.tone_mapping != TONE_MAPPING_NONE;
    std::size_t const total_num_patches = texture_patches.size();
    std::size_t remaining_patches = texture_patches.size();
#if !defined(_WIN32)
    std::ofstream tty("/dev/tty", std::ios_base::out);
#else
    std::ostream &tty = std::cout;
#endif
    // #pragma omp parallel
    // {
    // #pragma omp single
    // {

    while (!texture_patches.empty()) {
        unsigned int texture_size = calculate_texture_size(texture_patches, settings);

        texture_atlases->push_back(TextureAtlas::create(texture_size, type, grayscale));
        TextureAtlas::Ptr texture_atlas = texture_atlases->back();

        /* Try to insert each of the texture patches into the texture atlas. */
        std::size_t inserted = 0;
        std::list<TexturePatch::Ptr>::iterator it = texture_patches.begin();
        for (; it != texture_patches.end();) {
            std::size_t done_patches = total_num_patches - remaining_patches;
            int precent = static_cast<float>(done_patches)
                / total_num_patches * 100.0f;
            if (total_num_patches > 100
                && done_patches % (total_num_patches / 100) == 0) {

                tty << "\r\tWorking on atlas " << texture_atlases->size() << " "
                 << precent << "%... " << std::flush;
            }

            if (texture_atlas->insert(*it, gamma)) {
                it = texture_patches.erase(it);
                remaining_patches -= 1;
                inserted += 1;
            } else {
                ++it;
            }
        }

        if (inserted == 0) {
            texture_atlases->pop_back();
            patch_does_not_fit(texture_patches.front(), settings.max_texture_size);
        }
// #if !defined(_MSC_VER)
//         #pragma omp task
// #endif
        texture_atlas->finalize();
        if (texture_atlas->is_grayscale())
            texture_atlas->flatten_grayscale();
        std::string const material_name = std::string("material")
            + util::string::get_filled(texture_atlases->size() - 1, 4);
        texture_atlas->set_map_name(save_material_map(out_prefix, material_name, texture_atlas->get_image()));
        texture_atlas->release_image();
    }

    std::cout << "\r\tWorking on atlas " << texture_atlases->size()
        << " 100%... done." << std::endl;
    util::WallTimer timer;
    std::cout << "\tFinalizing texture atlases... " << std::flush;
// #if !defined(_MSC_VER)
//     #pragma omp taskwait
// #endif
    std::cout << "done. (Took: " << timer.get_elapsed_sec() << "s)" << std::endl;

    // /* End of single region */
    // }
    // /* End of parallel region. */
    // }
}

TEX_NAMESPACE_END
