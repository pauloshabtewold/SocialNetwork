#include <gtest/gtest.h>

#include <type_traits>

#include "incomingPost.h"
#include "network.h"
#include "post.h"
#include "user.h"

namespace {

// M-003-S9-yrcj normal: User and Network are not copy constructible or copy assignable but are move constructible and Post has a virtual destructor
static_assert(!std::is_copy_constructible_v<User>, "User must not be copy constructible");
static_assert(!std::is_copy_assignable_v<User>, "User must not be copy assignable");
static_assert(std::is_move_constructible_v<User>, "User must be move constructible");
static_assert(!std::is_copy_constructible_v<Network>, "Network must not be copy constructible");
static_assert(!std::is_copy_assignable_v<Network>, "Network must not be copy assignable");
static_assert(std::is_move_constructible_v<Network>, "Network must be move constructible");
static_assert(std::has_virtual_destructor_v<Post>, "Post must have a virtual destructor");

// M-003-S9-yrcj normal: User and Network are not copy constructible or copy assignable but are move constructible and Post has a virtual destructor
TEST(Ownership, M_003_S9_yrcj_copyDeletedMoveAllowedVirtualPostDestructor) {
    EXPECT_FALSE(std::is_copy_constructible_v<User>);
    EXPECT_FALSE(std::is_copy_assignable_v<User>);
    EXPECT_TRUE(std::is_move_constructible_v<User>);
    EXPECT_FALSE(std::is_copy_constructible_v<Network>);
    EXPECT_FALSE(std::is_copy_assignable_v<Network>);
    EXPECT_TRUE(std::is_move_constructible_v<Network>);
    EXPECT_TRUE(std::has_virtual_destructor_v<Post>);
    EXPECT_TRUE(std::has_virtual_destructor_v<IncomingPost>);
}

}  // namespace
