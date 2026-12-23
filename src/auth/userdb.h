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

    // Function to add a new user to the database
    bool addUser(const char* code, const char* name, const char* flags);

    // Function to change the rights of an existing user
    bool setUserFlags(const char* code, const char* flags);

    // Function to delete a user from the database
    bool deleteUser(const char* code);
};

extern UserDatabase UserDB;

