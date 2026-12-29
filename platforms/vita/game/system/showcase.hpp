#pragma once
/**
 * Shows what the disc has, whether the story is there or not: every model of the objects, every effect
 * and every screen. A build with -DVITA_SHOWCASE=ON meets that way the shader programs which would
 * otherwise only be made on the console, in the middle of a fight. The tour starts it, see tour.cpp.
 */
#include <string>

namespace vita::showcase {

/**
 * models: those of the archives in the file objects.txt of the data folder, a name in each line.
 * effects: those that the scene has loaded.
 * screens: those of the archives in the file screens.txt, a path of the disc in each line.
 */
void start(const std::string& what);
/** To be called where the objects of the scene are drawn. */
void draw();

}  // namespace vita::showcase
