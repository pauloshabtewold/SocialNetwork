#include "post.h"
#include "user.h"
#include <algorithm>
#include <string>
#include <utility>

// pre: none
// post: creates a Post object with id = 0, an empty message, zero likes, zero laughs, zero loves, and zero hates
Post::Post() : id_(0), message_(""), likes_(0) {}

// pre: none
// post: creates a Post object with the specified id, message, likes and reactor ids
Post::Post(std::size_t id, std::string message, std::size_t likes, Reactions reactions)
    : id_(id), message_(std::move(message)), likes_(likes),
      usersWhoLaughed_(std::move(reactions.laughed)),
      usersWhoLoved_(std::move(reactions.loved)),
      usersWhoHated_(std::move(reactions.hated)) {}

// pre: none
// post: returns a string containing the post message and the number of likes
std::string Post::displayPost() {
    return message_ + "\nLiked by " + std::to_string(likes_);
}

// pre: none
// post: returns the id of the post
std::size_t Post::getId() {
    return id_;
}

// pre: none
// post: returns the message of the post
std::string Post::getMessage() {
    return message_;
}

// pre: none
// post: returns the number of likes on the post
std::size_t Post::getLikes() {
    return likes_;
}

//pre: valid user object exists and is called in
//post: adds a Laugh and adds the user id of the user who laughed it
void Post::addLaugh(User* user) {
    usersWhoLaughed_.push_back(user->getId());
}

//pre: valid user object exists and is called in
//post: adds a Love and adds the user id of the user who loved it
void Post::addLove(User* user) {
    usersWhoLoved_.push_back(user->getId());
}

//pre: valid user object exists and is called in
//post: adds a Hate and adds the user id of the user who hated it
void Post::addHate(User* user) {
    usersWhoHated_.push_back(user->getId());
}

//pre: none
//post: returns the id of the user who laughed
std::vector<std::size_t>& Post::getUsersWhoLaughed(){
    return usersWhoLaughed_;
}

//pre: none
//post: returns the id of the user who loved
std::vector<std::size_t>& Post::getUsersWhoLoved() {
    return usersWhoLoved_;
}

//pre: none
//post: returns the id of the user who hated
std::vector<std::size_t>& Post::getUsersWhoHated(){
    return usersWhoHated_;
}

//pre: none
//post: returns the number of users who laughed, the size of getUsersWhoLaughed()
std::size_t Post::getLaughs(){
    return usersWhoLaughed_.size();
}

//pre: none
//post: returns the number of users who loved, the size of getUsersWhoLoved()
std::size_t Post::getLoves(){
    return usersWhoLoved_.size();
}

//pre: none
//post: returns the number of users who hated, the size of getUsersWhoHated()
std::size_t Post::getHates(){
    return usersWhoHated_.size();
}
