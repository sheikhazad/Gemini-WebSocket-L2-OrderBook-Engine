// Side.hpp
#pragma once

//Ensure the Side enum is strictly defined as 0 and 1 to avoid any bounds-checking overhead or unexpected casting issues.
enum class Side{
   BID = 0,
   ASK = 1
};