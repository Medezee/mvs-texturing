/*
 * Copyright (C) 2015, Nils Moehrle
 * TU Darmstadt - Graphics, Capture and Massively Parallel Computing
 * All rights reserved.
 *
 * This software may be modified and distributed under the terms
 * of the BSD 3-Clause license. See the LICENSE.txt file for details.
 */

#include <fstream>
#include <cstring>
#include <cerrno>

#include <util/exception.h>
#include <util/file_system.h>
#include <mve/image_io.h>

#include "material_lib.h"

namespace {

std::string
map_extension(mve::ImageBase::ConstPtr image) {
    if (image->get_type() == mve::IMAGE_TYPE_UINT16
        || image->get_type() == mve::IMAGE_TYPE_FLOAT) {
        return ".tif";
    }
    return ".png";
}

std::string
map_basename(std::string const & prefix, std::string const & material_name, std::string const & ext) {
    return util::fs::basename(prefix) + "_" + material_name + "_map_Kd" + ext;
}

std::string
map_path(std::string const & prefix, std::string const & material_name, std::string const & ext) {
    return prefix + "_" + material_name + "_map_Kd" + ext;
}

void
write_image(mve::ImageBase::Ptr image, std::string const & filename) {
    if (image->get_type() == mve::IMAGE_TYPE_FLOAT) {
        mve::image::save_tiff_float_file(std::dynamic_pointer_cast<mve::FloatImage>(image), filename);
    } else if (image->get_type() == mve::IMAGE_TYPE_UINT16) {
        mve::image::save_tiff_16_file(std::dynamic_pointer_cast<mve::RawImage>(image), filename);
    } else {
        mve::image::save_png_file(std::dynamic_pointer_cast<mve::ByteImage>(image), filename);
    }
}

}

std::string
save_material_map(std::string const & prefix, std::string const & material_name,
    mve::ImageBase::Ptr image) {
    std::string const ext = map_extension(image);
    write_image(image, map_path(prefix, material_name, ext));
    return map_basename(prefix, material_name, ext);
}

void
MaterialLib::save_to_files(std::string const & prefix) const {
    std::string filename = prefix + ".mtl";
    std::ofstream out(filename.c_str());
    if (!out.good())
        throw util::FileException(filename, std::strerror(errno));

    for (Material const & material : *this) {
        std::string map_name = material.diffuse_map_file;
        if (map_name.empty()) {
            std::string const ext = map_extension(material.diffuse_map);
            map_name = map_basename(prefix, material.name, ext);
        }

        out << "newmtl " << material.name << '\n'
            << "Ka 1.000000 1.000000 1.000000" << '\n'
            << "Kd 1.000000 1.000000 1.000000" << '\n'
            << "Ks 0.000000 0.000000 0.000000" << '\n'
            << "Tr 0.000000" << '\n' // *Tr*ansparancy vs. *d*issolve: Tr = 1.0 - d
            << "illum 1" << '\n'
            << "Ns 1.000000" << '\n'
            << "map_Kd " << map_name << std::endl;
    }
    out.close();

    for (Material const & material : *this) {
        if (!material.diffuse_map_file.empty() || material.diffuse_map == NULL)
            continue;
        std::string const ext = map_extension(material.diffuse_map);
        write_image(material.diffuse_map, map_path(prefix, material.name, ext));
    }
}
