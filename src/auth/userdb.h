#pragma once

#include <Arduino.h>
#include <LittleFS.h>
#include <ArduinoJson.h>

class UserDatabase {
private:
    static DynamicJsonDocument userData;  // Static document for storing JSON data
    const char* filename;
    const char* tempname;                 // the new list is written here first

    // Writes the list to tempname and checks that the file is complete
    bool writeTempFile();

public:
    UserDatabase(const char* filename, const char* tempname);

    // Function to load user data from JSON file
    bool loadUserData();

    // Function to save the current JSON data back to the file.
    // If it fails or the power is lost meanwhile, the old file stays as it was.
    bool saveUserData();

    // Function to find a user by their code (e.g. "ab1")
    bool findUser(const char* code, String &name, String &flags);

    // Function to check whether there is a user with this code
    bool userExists(const char* code);

    // Function to add a new user and save the list.
    // Returns false if the user exists already or saving failed, the list is then unchanged.
    bool addUser(const char* code, const char* name, const char* flags);

    // Function to change the rights of an existing user and save the list.
    // Returns false if there is no such user or saving failed, the list is then unchanged.
    bool setUserFlags(const char* code, const char* flags);

    // Function to change the name of an existing user and save the list.
    // Returns false if there is no such user or saving failed, the list is then unchanged.
    bool setUserName(const char* code, const char* name);

    // Function to delete a user and save the list.
    // Returns false if there is no such user or saving failed, the user is then still valid.
    bool deleteUser(const char* code);
};

extern UserDatabase UserDB;

