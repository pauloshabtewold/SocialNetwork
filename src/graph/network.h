#ifndef NETWORK_H
#define NETWORK_H

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>
#include <algorithm>
#include "user.h"
#include <queue>
#include "post.h"
#include "incomingPost.h"

namespace graphstore::detail {
struct PostRecord;
}

class Network {
public:
    // Default constructor
    // pre: none
    // post: creates a Network object with default values
    Network();

    // Network owns every User through unique_ptr, so a copy would have to
    // deep-copy all users and posts; copying is disabled and a move hands the
    // users over.
    Network(const Network&) = delete;
    Network& operator=(const Network&) = delete;
    Network(Network&&) = default;
    Network& operator=(Network&&) = default;
    ~Network() = default;

    // pre: fname is a valid filename
    // post: appends the users in the file and returns 0 with nothing written
    //       to diag, or returns -1 with one diag line per problem:
    //       - the file cannot be opened: "<file>: cannot open file", no user added
    //       - the count line is missing: "<file>:1: missing count line"
    //       - the file ends inside a record: "<file>:<line>: truncated user
    //         record", where <line> is the first missing line; the load stops
    //       - a record whose id is not its position in the network:
    //         "<file>:<line>: user id ..."; the load stops
    //       - a friend id naming no loaded user is dropped:
    //         "<file>:<line>: unknown friend id ..."
    //       Users read before the load stops stay in the network.
    int readUsers(const char* fname, std::ostream& diag = std::cerr);

    // pre: fname is a valid filename
    // post: writes the information into the file
    int writeUsers(const char* fname);

    // post: returns 0 and the network owns the User when user is not null and
    //       user->getId() == numUsers(); otherwise returns -1 and the User is
    //       destroyed. This keeps getUser(i)->getId() == i for every i.
    //       Friend ids are not checked here, because a friend may be added
    //       later; queries skip friend ids >= numUsers().
    int addUser(std::unique_ptr<User> user);

    // pre: s1 and s2 are valid names
    // post: creates a connection between the two Users
    int addConnection(std::string s1, std::string s2);

    // pre: s1 and s2 are valid names
    // post: removes a connection between the two Users
    int removeConnection(std::string s1, std::string s2);

    // pre: name is a valid name
    // post: returns the corresponding ID for the User, or -1 if not found
    std::size_t getId(std::string name);

    // pre: none
    // post: returns the number of Users in the Network
    std::size_t numUsers();

    // post: returns a non-owning pointer to the corresponding User, or nullptr
    //       when id >= numUsers(); valid while the Network lives and is not
    //       reloaded
    User* getUser(std::size_t id);
    
    // post: returns a vector containing the shortest path of IDs, or an empty
    //       vector when from or to >= numUsers()
    std::vector<std::size_t> shortestPath(std::size_t from, std::size_t to);

    // pre: distance is a non-negative integer
    // post: if a user is found at the distance, then to is set to the found id
    // post: when from >= numUsers() or no user is at the distance, returns an
    //       empty vector and sets to to std::size_t(-1) (SIZE_MAX)
    std::vector<std::size_t> distanceUser(std::size_t from, std::size_t& to, std::size_t distance);

    // post: returns a vector containing the ids of users who have the highest score and sets the score to the maximum score found
    // post: returns an empty vector and sets score to 0 when who >= numUsers()
    std::vector<std::size_t> suggestFriends(std::size_t who, std::size_t& score);

    // pre: the network is initialized with users and friend connections
    // post: returns a vector of vectors where each vector represents a disjoint set of users
    std::vector<std::vector<std::size_t>> groups();

    // pre: fname is a valid filename
    // post: stores the posts in the file and returns 0 with nothing written to
    //       diag, or returns -1 with one diag line per problem:
    //       - the file cannot be opened: "<file>: cannot open file", no post added
    //       - the count line is missing: "<file>:1: missing count line"
    //       - the file ends inside a record: "<file>:<line>: truncated post
    //         record", where <line> is the first missing line; the load stops
    //       - a post whose owner id or author name matches no user is dropped:
    //         "<file>:<line>: unknown owner id ..." or "... unknown author ..."
    //       - an access line other than public or private loads the post as
    //         private: "<file>:<line>: unknown access type ..."
    //       Posts read before the load stops stay in the network.
    int readPosts(const char* fname, std::ostream& diag = std::cerr);

    // pre: ownerId is a valid ID, incoming is a boolean that specifies whether the post is incoming or not, author is a valid ID, and isPublic is a boolean that specifies whether the post is public or not
    // post: adds a new user post with the next free post id; adds nothing when
    //       the owner, or the author of an incoming post, is unknown
    void addPost(std::size_t ownerId, std::string message, std::size_t likes, bool incoming, std::size_t author, bool isPublic);

    // pre: name is a valid name, howMany is a positive integer, showOnlyPublic is a boolean
    // post: returns non-owning pointers to the first howMany posts in load
    //       order, or an empty vector when no user has the name; showOnlyPublic
    //       is accepted but not applied
    std::vector<Post*> displayPosts(std::string name, std::size_t howMany, bool showOnlyPublic);

    // post: reseeds reaction generation; the same seed and call order give
    //       the same reactions
    void setRandomSeed(std::uint32_t seed);

private:
    std::vector<std::unique_ptr<User>> users_;

    // Reactions are drawn from a generator owned by the Network: seeding it
    // per post from the clock repeats values within one second.
    std::mt19937 rng_;

    // One above the largest post id held so far, so addPost never reuses an id.
    std::size_t nextPostId_ = 0;

    // post: removes friend ids >= numUsers() from users firstId and later,
    //       writes one diag line per removed id and returns how many were
    //       removed; friendLines[i] is the file line of user firstId + i
    std::size_t dropUnknownFriends(const char* fname, std::size_t firstId,
                                   const std::vector<std::size_t>& friendLines, std::ostream& diag);

    // post: adds the parsed post to its owner (and a plain copy to the author
    //       of an incoming post) and returns true, or writes one diag line and
    //       returns false when the owner or author is unknown (post dropped) or
    //       the access type is unknown (post loaded as private)
    bool storeLoadedPost(const graphstore::detail::PostRecord& record, const char* fname,
                         std::ostream& diag);

    // post: reactor ids for one new post; every id names an existing user
    Post::Reactions randomReactions();
    std::vector<std::size_t> randomReactorIds();

    // pre: from and 'visited are valid vectors with sizes equal to the number of users in the network, id_ is a valid user ID within the network
    // post: performs a depth-first search (DFS) starting from the user with ID currentId
    std::vector<std::size_t> dfs(std::size_t userId, std::vector<bool>& visited);
};

#endif // NETWORK_H
