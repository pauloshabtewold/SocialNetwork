#ifndef USER_H
#define USER_H

#include <cstddef>
#include <iostream>
#include <memory>
#include <string>
#include <vector>
#include <algorithm>
#include "post.h"
#include "incomingPost.h"

class User {
public:
	//CONSTRUCTOR

	//Default constructor
	//pre: none
	//post: creates user object with default values for id, name, birthyear, zipcode, and an empty friends vector
	User();
	
	//Parameterized Constructor
	//pre: id is an actual ID
	//post: creates a user object with values for id, name, birthyear, zipcode, and friends
	User(std::size_t id_, std::string name_, std::size_t year_, std::size_t zip_, std::vector<std::size_t> friends_);

	// User owns its posts through unique_ptr, so copying is disabled and a
	// move hands the posts over.
	User(const User&) = delete;
	User& operator=(const User&) = delete;
	User(User&&) = default;
	User& operator=(User&&) = default;
	~User() = default;
	
	//CONSTANT MEMBERS

	//pre: none
	//post: returns the ID of the User
	std::size_t getId() const;

	//pre: none
	//post: returns the name of the User
    std::string getName() const;

    //pre: none
    //post: returns the birth year of the user
    std::size_t getYear() const;

    //pre: none
    //post returns the zipcode of the user
    std::size_t getZip() const;

    //pre: none
    //post: returns a copy of the friend id list
    std::vector<std::size_t> getFriends() const;

    //MUTATING MEMBERS

	//pre: id is an actual ID
	//post: adds a friend with the id to the user's friends list
	void addFriend(std::size_t id);

	//pre: id is an actual ID
	//post deletes a friend with the given id, if they exist, from the user's friends list
	void deleteFriend(std::size_t id);

	// pre: post is not null
    // post: the user owns the post, appended after the existing ones
    void addPost(std::unique_ptr<Post> post);

	// pre: howMany is a positive integer, showOnlyPublic is a boolean
    // post: returns non-owning pointers to the first howMany posts in load
    //       order; showOnlyPublic is accepted but not applied
    std::vector<Post*> displayPosts(std::size_t howMany, bool showOnlyPublic);

private:
	std::size_t id_;
    std::string name_;
    std::size_t year_;
    std::size_t zip_;
    std::vector<std::size_t> friends_;
    std::vector<std::unique_ptr<Post>> messages_;
};

#endif // USER_H
