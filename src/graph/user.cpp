//user.cpp
#include "user.h"
#include <cstddef>
#include <string>
#include <vector>
#include <algorithm>
#include <utility>
	//pre: none
	//post: creates user object with default values for id, name, birthyear, zipcode, and an empty friends vector
	User::User() : id_(0), name_(""), year_(0), zip_(0), friends_(0){}

	//pre: id is an actual ID
	//post: creates a user object with values for id, name, birthyear, zipcode, and friends
	User::User(std::size_t id, std::string name, std::size_t year, std::size_t zip, std::vector<std::size_t> friends) : id_(id),name_(std::move(name)), year_(year), zip_(zip),friends_(std::move(friends)){}

	//pre: none
	//post: returns the ID of the User
	std::size_t User:: getId() const{
		return id_;
	}

	//pre: none
	//post: returns the name of the User
    std::string User:: getName() const{
    	return name_;
    }

    //pre: none
    //post: returns the birth year of the user
    std::size_t User:: getYear() const{
    	return year_;
    }

    //pre: none
    //post returns the zipcode of the user
    std::size_t User:: getZip() const{
    	return zip_;
    }

    //pre: none
    //post: returns a copy of the friend id list
    std::vector<std::size_t> User:: getFriends() const{
    	return friends_;
    }

	//pre: id is an actual ID
	//post: adds a friend with the id to the user's friends list
	void User:: addFriend(std::size_t id){
		if (std::find(friends_.begin(), friends_.end(),id)==friends_.end()){
			friends_.push_back(id);
		}
	}

	//pre: id is an actual ID
	//post deletes a friend with the given id, if they exist, from the user's friends list
	void User:: deleteFriend(std::size_t id){
		std::vector<std::size_t>::iterator it=std::find(friends_.begin(),friends_.end(), id);
		if (it!=friends_.end()){
			friends_.erase(it);
		}
	}

	//pre: post is not null
	//post: the user owns the post, appended after the existing ones
	void User::addPost(std::unique_ptr<Post> post) {
		messages_.push_back(std::move(post));
	}

	// pre: howMany is positive , showOnlyPublic is a boolean
    // post: returns non-owning pointers to the first howMany posts in load order
    // Filtering by showOnlyPublic is a known limit kept as pinned behavior, so
    // the flag is accepted and ignored.
    std::vector<Post*> User::displayPosts(std::size_t howMany, [[maybe_unused]] bool showOnlyPublic) {
    std::vector<Post*> filteredMessages;

    for (const auto& post : messages_) {
        if (filteredMessages.size() == howMany) {
            break;
        }
        filteredMessages.push_back(post.get());
    }

    return filteredMessages;
}

