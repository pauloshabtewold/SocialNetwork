#include "network.h"
#include <fstream>
#include <sstream>
#include <iostream>
#include <cstdlib>
#include <queue>
#include <stack>
#include <utility>

namespace graphstore::detail {

// One parsed post record of a posts file.
struct PostRecord {
    std::size_t id = 0;
    std::size_t idLine = 0;
    std::string message;
    std::size_t ownerId = 0;
    std::size_t likes = 0;
    bool incoming = false;
    std::string accessType;
    std::size_t accessLine = 0;
    std::string authorName;
};

}  // namespace graphstore::detail

namespace {

using graphstore::detail::PostRecord;

// At most 20 reactors per kind; a design constant, not a measured value.
constexpr std::size_t kMaxReactionsPerKind = 20;

// Reads a file line by line and remembers the 1-based number of the last line
// read, so load diagnostics can name file:line.
class LineReader {
public:
    explicit LineReader(const char* fname) : in_(fname) {}

    bool isOpen() const { return static_cast<bool>(in_); }

    bool next(std::string& line) {
        if (!std::getline(in_, line)) {
            return false;
        }
        ++lineNo_;
        return true;
    }

    int peek() { return in_.peek(); }

    std::size_t lineNo() const { return lineNo_; }

private:
    std::ifstream in_;
    std::size_t lineNo_ = 0;
};

// One parsed user record of a users file.
struct UserRecord {
    std::size_t id = 0;
    std::size_t idLine = 0;
    std::string name;
    std::size_t year = 0;
    std::size_t zip = 0;
    std::vector<std::size_t> friends;
    std::size_t friendsLine = 0;
};

// post: returns the number at the start of text, or 0 when there is none
std::size_t parseSize(const std::string& text) {
    std::stringstream ss(text);
    std::size_t value = 0;
    ss >> value;
    return value;
}

// writeUsers indents every field with a TAB, so names are trimmed on read to
// make a save-then-load return the original name.
std::string trimLeading(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t");
    return first == std::string::npos ? std::string() : text.substr(first);
}

// post: reads the leading count line into count and returns true, or writes one
//       diag line and returns false when the file cannot be opened or is empty
bool readCountLine(LineReader& in, const char* fname, std::ostream& diag, std::size_t& count) {
    if (!in.isOpen()) {
        diag << fname << ": cannot open file\n";
        return false;
    }
    std::string countLine;
    if (!in.next(countLine)) {
        diag << fname << ":1: missing count line\n";
        return false;
    }
    count = parseSize(countLine);
    return true;
}

// post: fills record from the next five lines and returns true, or returns
//       false when the file ends first
bool readUserRecord(LineReader& in, UserRecord& record) {
    std::string idLine, nameLine, yearLine, zipLine, friendsLine;
    if (!in.next(idLine)) {
        return false;
    }
    record.idLine = in.lineNo();
    if (!in.next(nameLine) || !in.next(yearLine) || !in.next(zipLine) || !in.next(friendsLine)) {
        return false;
    }
    record.friendsLine = in.lineNo();
    record.id = parseSize(idLine);
    record.name = trimLeading(nameLine);
    record.year = parseSize(yearLine);
    record.zip = parseSize(zipLine);
    std::stringstream fs(friendsLine);
    std::size_t friendId = 0;
    while (fs >> friendId) {
        record.friends.push_back(friendId);
    }
    return true;
}

// post: fills record from the next four lines, plus the access type and author
//       lines when the next line starts with 'p' (public or private), and
//       returns true, or returns false when the file ends first
bool readPostRecord(LineReader& in, PostRecord& record) {
    std::string idLine, ownerLine, likesLine;
    if (!in.next(idLine)) {
        return false;
    }
    record.idLine = in.lineNo();
    if (!in.next(record.message) || !in.next(ownerLine) || !in.next(likesLine)) {
        return false;
    }
    record.id = parseSize(idLine);
    record.ownerId = parseSize(ownerLine);
    record.likes = parseSize(likesLine);
    record.incoming = in.peek() == 'p';
    if (!record.incoming) {
        return true;
    }
    if (!in.next(record.accessType)) {
        return false;
    }
    record.accessLine = in.lineNo();
    return in.next(record.authorName);
}

}  // namespace

// Default constructor
// pre: none
// post: creates a Network object with default values
Network::Network() : rng_(std::random_device{}()) {}

void Network::setRandomSeed(std::uint32_t seed) {
    rng_.seed(seed);
}

// pre: fname is a valid filename
// post: appends the users in the file; see network.h for the rejection rules
int Network::readUsers(const char* fname, std::ostream& diag) {
    LineReader in(fname);
    std::size_t count = 0;
    if (!readCountLine(in, fname, diag, count)) {
        return -1;
    }
    const std::size_t firstId = users_.size();
    std::vector<std::size_t> friendLines;
    int status = 0;

    for (std::size_t i = 0; i < count; i++) {
        UserRecord record;
        if (!readUserRecord(in, record)) {
            diag << fname << ":" << in.lineNo() + 1 << ": truncated user record\n";
            status = -1;
            break;
        }
        const std::size_t position = users_.size();
        if (addUser(std::make_unique<User>(record.id, record.name, record.year, record.zip,
                                           std::move(record.friends))) != 0) {
            diag << fname << ":" << record.idLine << ": user id " << record.id
                 << " does not match position " << position << "\n";
            status = -1;
            break;
        }
        friendLines.push_back(record.friendsLine);
    }

    // Friend ids are checked after the loop because a friend line may name a
    // user that appears later in the file.
    if (dropUnknownFriends(fname, firstId, friendLines, diag) > 0) {
        status = -1;
    }
    return status;
}

std::size_t Network::dropUnknownFriends(const char* fname, std::size_t firstId,
                                        const std::vector<std::size_t>& friendLines,
                                        std::ostream& diag) {
    std::size_t dropped = 0;
    for (std::size_t i = 0; i < friendLines.size(); i++) {
        User* user = users_[firstId + i].get();
        for (std::size_t friendId : user->getFriends()) {
            if (friendId >= numUsers()) {
                diag << fname << ":" << friendLines[i] << ": unknown friend id " << friendId << "\n";
                user->deleteFriend(friendId);
                dropped++;
            }
        }
    }
    return dropped;
}

// pre: fname is a valid filename
// post: writes the information into the file
int Network::writeUsers(const char* fname) {

    std::ofstream outFile(fname);
    if (!outFile) {
        return -1;
    }

    outFile << numUsers() << std::endl;

    for (const auto& user : users_) {

        outFile << user->getId() << ":" << std::endl;
        outFile << "\t" << user->getName() << std::endl;
        outFile << "\t" << user->getYear() << std::endl;
        outFile << "\t" << user->getZip() << std::endl;
        std::vector<std::size_t> friends = user->getFriends();
        outFile << "\t";

        for (std::size_t friendId : friends) {
            outFile << friendId << " ";
        }

        outFile << std::endl;
    }

    outFile.close();

    return 0;
}

// post: see network.h for the acceptance rule
int Network::addUser(std::unique_ptr<User> user) {
    // Every traversal indexes users_ by id, so a user whose id is not its
    // position would make later lookups read the wrong user.
    if (user == nullptr || user->getId() != users_.size()) {
        return -1;
    }
    users_.push_back(std::move(user));
    return 0;
}

// pre: s1 and s2 are valid names
// post: creates a connection between the two Users
int Network::addConnection(std::string s1, std::string s2) {
    User* user1 = nullptr;
    User* user2 = nullptr;

    for (const auto& user : users_) {
        if (user->getName() == s1) {
            user1 = user.get();
        } 
        else if (user->getName() == s2) {
            user2 = user.get();
        }
    }

    if (user1 == nullptr || user2 == nullptr) {
        return -1; 
    }

    user1->addFriend(user2->getId());
    user2->addFriend(user1->getId());

    return 0;
}

// pre: s1 and s2 are valid names
// post: removes a connection between the two Users
int Network::removeConnection(std::string s1,std::string s2) {
    User* user1 = nullptr;
    User* user2 = nullptr;

    for (const auto& user : users_) {
        if (user->getName() == s1) {
            user1 = user.get();
        } 
        else if (user->getName() == s2) {
            user2 = user.get();
        }
    }

    if (user1 == nullptr || user2 == nullptr) {
        return -1;
    }

    user1->deleteFriend(user2->getId());
    user2->deleteFriend(user1->getId());

    return 0;
}

// pre: name is a valid name
// post: returns the corresponding ID for the User, or -1 if not found
std::size_t Network::getId(std::string name) {
    for (const auto& user : users_) {
        if (user->getName() == name) {
            return user->getId();
        }
    }
    return -1;
}

// pre: none
// post: returns the number of Users in the Network
std::size_t Network::numUsers() {
    return users_.size();
}

// pre: id is a valid ID
// post: returns a pointer to the corresponding User, or nullptr if not found
User* Network::getUser(std::size_t id) {
    // addUser keeps users_[i]->getId() == i, so the id is the index.
    if (id >= users_.size()) {
        return nullptr;
    }
    return users_[id].get();
}

// pre: from and to are valid IDs
// post: returns a vector containing the shortest path of IDs
std::vector<std::size_t> Network::shortestPath(std::size_t from, std::size_t to) {
    std::vector<std::size_t> shortestpath;
    // The arrays below are indexed by id, so an out-of-range id is undefined
    // behavior without this check; distanceUser and suggestFriends check too.
    if (from >= numUsers() || to >= numUsers()) {
        return shortestpath;
    }
    std::vector<std::size_t> prev(numUsers(), -1);
    std::queue<std::size_t> q;
    std::vector<bool> visited(numUsers(), 0);

    q.push(from);
    visited[from] = true;

    while (!q.empty()) {
        std::size_t currentId = q.front();
        q.pop();

        if (currentId == to) {
                
            while (currentId != from) {
                shortestpath.push_back(currentId);
                currentId = prev[currentId];
            }

            shortestpath.push_back(from);
            std::reverse(shortestpath.begin(), shortestpath.end());
            return shortestpath;
            
        }      
        for (std::size_t friendId : users_[currentId]->getFriends()) {
            
            if (friendId < visited.size() && !visited[friendId]) {
                
                visited[friendId] = true;
                prev[friendId] = currentId;
                q.push(friendId);
            
            }
        
        }
    }

    return shortestpath;
}

// pre: from and to are valid ids within the network
// pre: distance is a non-negative integer
// post: if a user is found at the distance, then to is set to the found id
// post: if no user is found at the distance, then to is set to -1
std::vector<std::size_t> Network::distanceUser(std::size_t from, std::size_t& to, std::size_t distance) {
    std::vector<std::size_t> finalpath;
    if (from >= numUsers()) {
        to = -1;
        return finalpath;
    }
    
    for (std::size_t id_ = 0; id_ < numUsers(); id_++) {
        if (id_ != from) {
            std::vector<std::size_t> shortestpath = shortestPath(from, id_);
            if (shortestpath.size() == distance + 1) {
                to = id_;
                finalpath = shortestpath;
                return finalpath;
            }
        }
    }

    to = -1;
    return finalpath;
}

// pre: who is a valid id
// post: returns a vector containing the ids of users who have the highest score and sets the score to the maximum score found
std::vector<std::size_t> Network::suggestFriends(std::size_t who, std::size_t& score) {
    if (who >= numUsers()) {
        score = 0;
        return {};
    }
    std::vector<std::size_t> testdistance(numUsers(), 0);
    score = -1;
    for (std::size_t i = 0; i < numUsers(); i++) {
        
        if (i == who) {
            continue;
        }

        std::vector<std::size_t> currenttestpath = shortestPath(who, i);
        
        if (!currenttestpath.empty()) {
            testdistance[i] = currenttestpath.size() - 1;
        }
    }

    std::vector<std::size_t> suggestedFriends;
    std::size_t max = 0;
    for (std::size_t i = 0; i < testdistance.size(); i++) {
        
        if (testdistance[i] == 2) {
            std::vector<std::size_t> friends = getUser(i)->getFriends();
            std::size_t count = 0;
            
            for (std::size_t element : friends) {
                User* friendUser = getUser(element);
                if (friendUser == nullptr) {
                    continue;
                }
                std::vector<std::size_t> friendsWithUser = friendUser->getFriends();
                
                for (std::size_t potentialFriend : friendsWithUser) {
                    
                    if (potentialFriend == who) {
                        count ++;
                    }
                }
            }
            
            if (count > max) {
                suggestedFriends.clear();
                suggestedFriends.push_back(i);
                max = count;
                
            } 

            else if (count == max) {
                suggestedFriends.push_back(i);
            }
        }
    }

    score = max;
    return suggestedFriends;
}

// pre: the network is initialized with users and friend connections
// post: returns a vector of vectors where each vector represents a disjoint set of users
std::vector<std::vector<std::size_t>> Network::groups() {
    std::vector<bool> visited(numUsers(), 0);
    std::vector<std::vector<std::size_t>> connectedComponents;

    for (std::size_t id_ = 0; id_ < numUsers(); id_++) {
        if (!visited[id_]) {
            std::vector<std::size_t> connectedComponent = dfs(id_, visited);
            connectedComponents.push_back(connectedComponent);
        }
    }

    return connectedComponents;
}

// pre: from and 'visited are valid vectors with sizes equal to the number of users in the network, id_ is a valid user ID within the network
// post: performs a depth-first search (DFS) starting from the user with ID currentId
std::vector<std::size_t> Network::dfs(std::size_t id_, std::vector<bool>& visited) {
    std::vector<std::size_t> connectedComponent;
    std::stack<std::size_t> stack;

    stack.push(id_);
    visited[id_] = true;

    while (!stack.empty()) {
        std::size_t currentId = stack.top();
        stack.pop();
        connectedComponent.push_back(currentId);

        User* currentUser = getUser(currentId);
        std::vector<std::size_t> friends = currentUser->getFriends();

        for (std::size_t friendId : friends) {
            if (friendId < visited.size() && !visited[friendId]) {
                stack.push(friendId);
                visited[friendId] = true;
            }
        }
    }

    return connectedComponent;
}

// pre: ownerId is a valid user ID, incoming is a boolean that specifies whether the post is incoming or not, author is a valid user ID, and isPublic is a boolean that specifies whether the post is public or not
// post: adds a new user post with the next free post id; adds nothing when the owner, or the author of an incoming post, is unknown
void Network::addPost(std::size_t ownerId, std::string message, std::size_t likes, bool incoming, std::size_t author, bool isPublic) {
    User* user = getUser(ownerId);
    if (user == nullptr) {
        return;
    }

    std::unique_ptr<Post> newPost;
    if (incoming) {
        User* authorUser = getUser(author);
        if (authorUser == nullptr) {
            return;
        }
        newPost = std::make_unique<IncomingPost>(nextPostId_, message, likes, isPublic,
                                                 authorUser->getName(), randomReactions());
    }

    else {
        newPost = std::make_unique<Post>(nextPostId_, message, likes, randomReactions());
    }

    nextPostId_++;
    user->addPost(std::move(newPost));
}

// pre: name is a valid user name, howMany is a positive integer, showOnlyPublic is a boolean
// post: returns non-owning pointers to the first howMany posts in load order, or an empty vector when no user has the name
std::vector<Post*> Network::displayPosts(std::string name, std::size_t howMany, bool showOnlyPublic) {
    for (const auto& curr : users_) {
        if (curr->getName() == name) {
            return curr->displayPosts(howMany, showOnlyPublic);
        }
    }
    return {};
}

// Pre: fname is a valid filename
// Post: stores the posts in the file; see network.h for the rejection rules
int Network::readPosts(const char* fname, std::ostream& diag) {
    LineReader in(fname);
    std::size_t count = 0;
    if (!readCountLine(in, fname, diag, count)) {
        return -1;
    }
    int status = 0;

    for (std::size_t i = 0; i < count; i++) {
        PostRecord record;
        if (!readPostRecord(in, record)) {
            diag << fname << ":" << in.lineNo() + 1 << ": truncated post record\n";
            return -1;
        }
        if (!storeLoadedPost(record, fname, diag)) {
            status = -1;
        }
    }
    return status;
}

bool Network::storeLoadedPost(const PostRecord& record, const char* fname, std::ostream& diag) {
    User* owner = getUser(record.ownerId);
    if (owner == nullptr) {
        diag << fname << ":" << record.idLine << ": unknown owner id " << record.ownerId << "\n";
        return false;
    }

    bool clean = true;
    if (!record.incoming) {
        owner->addPost(std::make_unique<Post>(record.id, record.message, record.likes, randomReactions()));
    }
    else {
        User* author = getUser(getId(record.authorName));
        if (author == nullptr) {
            diag << fname << ":" << record.idLine << ": unknown author \"" << record.authorName
                 << "\" for post id " << record.id << "\n";
            return false;
        }
        // An access line other than public or private loads as private and is
        // reported, and fails the load, so the file can be fixed.
        const bool isPublic = record.accessType == "public";
        if (!isPublic && record.accessType != "private") {
            diag << fname << ":" << record.accessLine << ": unknown access type \"" << record.accessType
                 << "\" for post id " << record.id << "\n";
            clean = false;
        }
        owner->addPost(std::make_unique<IncomingPost>(record.id, record.message, record.likes, isPublic,
                                                      record.authorName, randomReactions()));
        author->addPost(std::make_unique<Post>(record.id, record.message, record.likes, randomReactions()));
    }

    nextPostId_ = std::max(nextPostId_, record.id + 1);
    return clean;
}

Post::Reactions Network::randomReactions() {
    // Braced initializers evaluate left to right, so a seed gives the same
    // laughed, loved and hated lists on every compiler.
    return {randomReactorIds(), randomReactorIds(), randomReactorIds()};
}

// Reactor ids are drawn from existing users so none can dangle, and the count
// is capped at numUsers() because more distinct ids than users cannot exist.
std::vector<std::size_t> Network::randomReactorIds() {
    const std::size_t users = numUsers();
    std::uniform_int_distribution<std::size_t> countDist(0, std::min(kMaxReactionsPerKind, users));
    const std::size_t count = countDist(rng_);
    std::vector<std::size_t> ids;
    // Floyd's sampling draws count distinct ids in exactly count steps, so the
    // loop stays bounded even when count equals the number of users.
    for (std::size_t j = users - count; j < users; j++) {
        const std::size_t candidate = std::uniform_int_distribution<std::size_t>(0, j)(rng_);
        const bool taken = std::find(ids.begin(), ids.end(), candidate) != ids.end();
        ids.push_back(taken ? j : candidate);
    }
    return ids;
}
