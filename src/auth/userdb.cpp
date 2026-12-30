#include "userdb.h"
#include "LL_Lib.h"

// Initialize the static userData object
DynamicJsonDocument UserDatabase::userData(1024*32);

// Constructor to initialize the filenames
UserDatabase::UserDatabase(const char* filename, const char* tempname) : filename(filename), tempname(tempname) {}

// Reads the whole file without storing anything. Reports syntax errors only.
static DeserializationError checkJsonSyntax(File &file) {
    StaticJsonDocument<16> filter;
    filter.set(false);                  // keep nothing
    StaticJsonDocument<16> scratch;
    return deserializeJson(scratch, file, DeserializationOption::Filter(filter));
}

// Function to load user data from JSON file
bool UserDatabase::loadUserData() {
    File file = LittleFS.open(filename, "r");
    if (!file) {
        LL_Log.println("Error opening the file");
        return false;
    }

    // Check pass: a file with a syntax error must not touch the list in memory
    DeserializationError error = checkJsonSyntax(file);
    file.close();
    if (error) {
        LL_Log.print("Error parsing the JSON file: ");
        LL_Log.println(error.c_str());
        LL_Log.println("User list in memory was not changed.");
        return false;
    }

    // The file passed the check, now load it for real
    file = LittleFS.open(filename, "r");
    if (!file) {
        LL_Log.println("Error opening the file");
        return false;
    }

    error = deserializeJson(userData, file);
    if (error) {
        LL_Log.print("Error parsing the JSON file: ");
        LL_Log.println(error.c_str());
        file.close();
        return false;
    }

    file.close();
    return true;
}

// Function to find a user by their code (e.g. "ab1")
bool UserDatabase::findUser(const char* code, String &name, String &flags) {
    JsonObject users = userData["users"];
    if (!users.containsKey(code)) {
        LL_Log.println("User not found");
        return false;
    }

    JsonObject user = users[code];
    name = user["name"].as<String>();
    flags = user["flags"].as<String>();
    return true;
}

// Function to check whether there is a user with this code
bool UserDatabase::userExists(const char* code) {
    JsonObject users = userData["users"];
    return users.containsKey(code);
}

// Function to add a new user and save the list
bool UserDatabase::addUser(const char* code, const char* name, const char* flags) {
    JsonObject users = userData["users"];

    // Check if user already exists
    if (users.containsKey(code)) {
        LL_Log.println("User already exists");
        return false;
    }

    // Create a new user object
    JsonObject newUser = users.createNestedObject(String(code));
    newUser["name"] = String(name);
    newUser["flags"] = String(flags);

    if (!saveUserData()) {
        users.remove(code);                // not in the file, so not in memory either
        return false;
    }
    LL_Log.println("User added successfully");
    return true;
}

// Function to change the rights of an existing user and save the list
bool UserDatabase::setUserFlags(const char* code, const char* flags) {
    JsonObject users = userData["users"];
    if (!users.containsKey(code)) {
        LL_Log.println("User not found");
        return false;
    }
    String oldFlags = users[code]["flags"].as<String>();
    users[code]["flags"] = String(flags);

    if (!saveUserData()) {
        users[code]["flags"] = oldFlags;   // still in the file, so still valid in memory
        return false;
    }
    return true;
}

// Function to change the name of an existing user and save the list
bool UserDatabase::setUserName(const char* code, const char* name) {
    JsonObject users = userData["users"];
    if (!users.containsKey(code)) {
        LL_Log.println("User not found");
        return false;
    }
    String oldName = users[code]["name"].as<String>();
    users[code]["name"] = String(name);

    if (!saveUserData()) {
        users[code]["name"] = oldName;     // still in the file, so still valid in memory
        return false;
    }
    return true;
}

// Function to delete a user and save the list
bool UserDatabase::deleteUser(const char* code) {
    JsonObject users = userData["users"];

    // Check if user exists
    if (!users.containsKey(code)) {
        LL_Log.println("User not found");
        return false;
    }

    String oldName = users[code]["name"].as<String>();
    String oldFlags = users[code]["flags"].as<String>();
    users.remove(code);

    if (!saveUserData()) {
        // still in the file, so still valid in memory
        JsonObject user = users.createNestedObject(String(code));
        user["name"] = oldName;
        user["flags"] = oldFlags;
        // no room left in memory to put the user back: read the unchanged file again
        if (userData.overflowed()) loadUserData();
        return false;
    }
    LL_Log.println("User deleted successfully");
    return true;
}

bool UserDatabase::writeTempFile() {
    File file = LittleFS.open(tempname, "w");
    if (!file) return false;
    serializeJsonPretty(userData, file);
    file.flush();        // if the flash is full, a failing close() would keep the file marked as open
    file.close();

    file = LittleFS.open(tempname, "r");
    if (!file) return false;
    // LittleFS checks the written data itself, but does not tell us here if some of it is missing
    bool ok = (file.size() == measureJsonPretty(userData));
    file.close();
    return ok;
}

// Function to save the current JSON data back to the file
bool UserDatabase::saveUserData() {
    // Opening a file for writing empties it at once, so never open the valid list for writing
    if (!writeTempFile()) {
        LL_Log.println("Not saved: writing the new user file failed, the old one stays valid");
        LittleFS.remove(tempname);
        return false;
    }

    // Replaces the old file in one step: after a power loss there is either the old or the new list
    if (!LittleFS.rename(tempname, filename)) {
        LL_Log.println("Not saved: the new user file could not replace the old one");
        LittleFS.remove(tempname);
        return false;
    }

    LL_Log.println("User data saved successfully");
    return true;
}

// default instance
UserDatabase UserDB("/db.json", "/db.new");
