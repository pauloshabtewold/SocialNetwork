#include "incomingPost.h"

#include <utility>

// Pre: none
// Post: stores message + " From: " + authorName as the message (no separate author field), plus isPublic and the reactor ids
IncomingPost::IncomingPost(std::size_t id, std::string message, std::size_t likes, bool isPublic, std::string authorName,
                           Post::Reactions reactions)
    : Post(id, message + " From: " + authorName, likes, std::move(reactions)), isPublic_(isPublic) {}


// Pre: none
// Post: creates an IncomingPost object with default values (id = 0, empty message, 0 likes, isPublic = false)
IncomingPost::IncomingPost() : isPublic_(false){}

// pre: none
// post: returns a string containing the post message, likes, post type ("Public" or "Private"), and author's name
std::string IncomingPost::displayPost() {
    std::string postType;
    if (isPublic_) {
        postType = "Public: ";
    }

    else {
        postType = "Private: ";
    }

    return postType + Post::displayPost() + "\n";
}


// pre: none
// post: returns true if the post is public, false if it's private
bool IncomingPost::isPublic() {
    return isPublic_;
}
