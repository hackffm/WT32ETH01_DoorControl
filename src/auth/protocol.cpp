#include "protocol.h"

#include "LL_Lib.h"
#include <elapsedMillis.h>

#include <FS.h>
#include <LittleFS.h>

#include <Crypto.h>
#include <Ed25519.h>
//#include "c25519_22b.hpp"
#include <RNG.h>
#include "esp_random.h"

#include "userdb.h"
#include "network/lan.h"

#include "door.h"

#define PROTOMINLEN (4+64+32+32+8+1)

extern bool debugUnlocked;
extern const char* hostname;

bool addAllUnknownUsers = false;

const int maxChallenges = 8;
const uint32_t maxChallengeLife = 120000; // 2min

struct sChallenge {
  uint8_t challenge[8];
  uint8_t publicKey[32];
  uint32_t timestamp; // 0 = invalid challenge, otherwise millis
};

sChallenge Challenges[maxChallenges];

uint8_t lastUnknownPublicKey[32];
uint8_t lastUnknownName[32];


// Generate random challenge
void generateChallenge(uint8_t *challenge) {
  esp_fill_random(challenge, 8);
}

/**
 * Ckecks if challenge is valid, get new challenge
 * Returns new challenge in challenge[8]
 * Pubkey[32]
 */
bool getChallenge(uint8_t *challenge, const uint8_t *pubkey) {
  bool ret = false;
  
  int pubkeyindex = -1;

  // Scan through challenges, remove too old ones, find matching challenge
  for(int i=0; i<maxChallenges; i++) {
    if(Challenges[i].timestamp != 0) {
      if((millis() - Challenges[i].timestamp) > maxChallengeLife) Challenges[i].timestamp = 0;
    } 
    if(Challenges[i].timestamp != 0) {
      if(memcmp(Challenges[i].publicKey, pubkey, 32) == 0) {
        pubkeyindex = i;
        if(memcmp(Challenges[i].challenge, challenge, 8) == 0) {
          ret = true;
          // Get next challenge 
          generateChallenge(Challenges[i].challenge);
          memcpy(challenge, Challenges[i].challenge, 8);
          Challenges[i].timestamp = millis();
        }  
      }  
    }  
  }

  // Get and store new challenge
  if(ret == false) {
    // Slot for pubkey already available?
    if(pubkeyindex < 0) {
      // Try find empty slot or overwrite oldest timestamp
      uint32_t oldest = 0;
      for(int i=0; i<maxChallenges; i++) {
        if(Challenges[i].timestamp == 0) {
          pubkeyindex = i;
          break;
        } else {
          uint32_t age = millis() - Challenges[i].timestamp;
          if(age > oldest) {
            oldest = age;
            pubkeyindex = i;
          }
        }
      }
    }  
    memcpy(Challenges[pubkeyindex].publicKey, pubkey, 32);
    generateChallenge(Challenges[pubkeyindex].challenge);
    memcpy(challenge, Challenges[pubkeyindex].challenge, 8);
    Challenges[pubkeyindex].timestamp = millis();      
  }  

  return ret;
}

// One-time tickets for fetching the user list over HTTP (command 'L')
const int maxListTickets = 4;
const uint32_t maxListTicketLife = 10000; // 10 s

struct sListTicket {
  char ticket[17];       // 16 hex digits
  uint8_t publicKey[32]; // user the ticket was issued to
  uint32_t timestamp;    // millis when issued
  bool open;             // true = slot holds a ticket that can still be used
};

static sListTicket ListTickets[maxListTickets] = {};   // all slots start empty (open = false)

// Creates a new ticket for this user. A user holds at most one ticket: an open one
// of the same user is replaced. Tickets of other users are never replaced.
// Returns NULL when all slots hold open tickets of other users.
static const char* newListTicket(const uint8_t *pubkey) {
  int slot = -1;
  for(int i = 0; i < maxListTickets; i++) {
    bool isFree = !ListTickets[i].open || ((millis() - ListTickets[i].timestamp) > maxListTicketLife);
    if(!isFree && (memcmp(ListTickets[i].publicKey, pubkey, 32) == 0)) { slot = i; break; }
    if(isFree && (slot == -1)) slot = i;
  }
  if(slot == -1) return NULL;
  memcpy(ListTickets[slot].publicKey, pubkey, 32);
  uint8_t rnd[8];
  esp_fill_random(rnd, 8);
  for(int i = 0; i < 8; i++) sprintf(&ListTickets[slot].ticket[i * 2], "%02x", rnd[i]);
  ListTickets[slot].timestamp = millis();
  ListTickets[slot].open = true;
  return ListTickets[slot].ticket;
}

// Checks a ticket. A matching ticket is used up by this call.
bool protocolUseListTicket(const char *ticket) {
  if(ticket == NULL) return false;
  for(int i = 0; i < maxListTickets; i++) {
    if(!ListTickets[i].open) continue;
    if((millis() - ListTickets[i].timestamp) > maxListTicketLife) { ListTickets[i].open = false; continue; }
    if(strcmp(ticket, ListTickets[i].ticket) == 0) { ListTickets[i].open = false; return true; }
  }
  return false;
}

// All rights a user can have
static const char *allFlags = "stCOURaAG";

// Reads the public key behind the command letter: 64 hex digits, only 0-9 and a-f.
// key: gets the 64 digits and a zero at the end.
// Returns false if the message is too short or contains another character.
static bool readKey(const uint8_t *cmd, size_t cmdLen, char key[65]) {
  if(cmdLen < 65) return false;
  for(int i = 0; i < 64; i++) {
    char ch = (char)cmd[1 + i];
    if(!(((ch >= '0') && (ch <= '9')) || ((ch >= 'a') && (ch <= 'f')))) return false;
    key[i] = ch;
  }
  key[64] = 0;
  return true;
}

// Command 'G': set the rights of an existing user.
// cmd: 'G' + 64 hex digits (public key of that user) + complete new rights (0 to 9 letters)
// Returns NULL on success, otherwise the reason for the refusal.
static const char* setRights(const uint8_t *cmd, size_t cmdLen, const String &callerKey, const String &callerFlags) {
  if(cmdLen > 65 + 9) return " Bad request!";

  char target[65];
  if(!readKey(cmd, cmdLen, target)) return " Bad request!";

  // every letter of the request must be a right
  for(size_t i = 65; i < cmdLen; i++) {
    char ch = (char)cmd[i];
    if((ch == 0) || (strchr(allFlags, ch) == NULL)) return " Bad request!";
  }

  if(callerKey == target) return " Not allowed for own key!";
  String oldName, oldFlags;
  if(!UserDB.findUser(target, oldName, oldFlags)) return " User not found!";

  // the request is the complete new state;
  // a right may only differ from the old state if the sender holds it
  char flags[10];
  size_t n = 0;
  for(const char *p = allFlags; *p != 0; p++) {
    bool wanted = (memchr(&cmd[65], *p, cmdLen - 65) != NULL);
    bool had = (oldFlags.indexOf(*p) != -1);
    if((wanted != had) && (callerFlags.indexOf(*p) == -1)) return " Not enough rights!";
    if(wanted) flags[n++] = *p;
  }
  flags[n] = 0;

  if(!UserDB.setUserFlags(target, flags)) return " Not saved!";
  return NULL;
}

// Checks a user name: 1 to 32 bytes of valid UTF-8, no control characters, not only spaces.
static bool nameAllowed(const uint8_t *s, size_t n) {
  if((n < 1) || (n > 32)) return false;
  bool onlySpaces = true;
  size_t i = 0;
  while(i < n) {
    uint8_t c = s[i];
    if(c != ' ') onlySpaces = false;
    if(c < 0x80) {
      if((c < 0x20) || (c == 0x7f)) return false;
      i++;
      continue;
    }
    // first byte of a longer character: number of following bytes and smallest valid value
    size_t more; uint32_t value, smallest;
    if((c & 0xe0) == 0xc0)      { more = 1; value = c & 0x1f; smallest = 0xa0; }   // below 0xa0: control characters
    else if((c & 0xf0) == 0xe0) { more = 2; value = c & 0x0f; smallest = 0x800; }
    else if((c & 0xf8) == 0xf0) { more = 3; value = c & 0x07; smallest = 0x10000; }
    else return false;
    if(more >= n - i) return false;                         // cut off in the middle of a character
    for(size_t k = 1; k <= more; k++) {
      if((s[i + k] & 0xc0) != 0x80) return false;
      value = (value << 6) | (s[i + k] & 0x3f);
    }
    if((value < smallest) || (value > 0x10ffff) || ((value >= 0xd800) && (value <= 0xdfff))) return false;
    i += more + 1;
  }
  return !onlySpaces;
}

// Command 'N': set the name of an existing user, the own entry is allowed too.
// cmd: 'N' + 64 hex digits (public key of that user) + new name (1 to 32 bytes)
// Returns NULL on success, otherwise the reason for the refusal.
static const char* setName(const uint8_t *cmd, size_t cmdLen) {
  char target[65];
  if(!readKey(cmd, cmdLen, target)) return " Bad request!";

  if(!nameAllowed(&cmd[65], cmdLen - 65)) return " Bad name!";
  char name[33];
  memcpy(name, &cmd[65], cmdLen - 65);
  name[cmdLen - 65] = 0;

  if(!UserDB.userExists(target)) return " User not found!";
  if(!UserDB.setUserName(target, name)) return " Not saved!";
  return NULL;
}

// Command 'D': delete an existing user.
// cmd: 'D' + 64 hex digits (public key of that user), nothing behind it
// Returns NULL on success, otherwise the reason for the refusal.
static const char* removeUser(const uint8_t *cmd, size_t cmdLen, const String &callerKey, const String &callerFlags) {
  char target[65];
  if((cmdLen != 65) || !readKey(cmd, cmdLen, target)) return " Bad request!";

  if(callerKey == target) return " Not allowed for own key!";
  String name, flags;
  if(!UserDB.findUser(target, name, flags)) return " User not found!";

  // a user who holds a right that the sender lacks must stay
  for(const char *p = allFlags; *p != 0; p++) {
    if((flags.indexOf(*p) != -1) && (callerFlags.indexOf(*p) == -1)) return " Not enough rights!";
  }

  if(!UserDB.deleteUser(target)) return " Not saved!";
  return NULL;
}

/**
 * data + len: input data, including preemble "D00r", all binary
 * answer + anslen: output data buffer, 250 bytes recommended.
 * sourceid: 0 espnow near, 1 websocket local, 2 espnow far
 * returns false when no answer is given because something is wrong.
 * 
 * Protocol Rx:
 * Off Len
 *   0   4  Preemble "D00r"
 *   4  64  Signature
 *  68  32  Public Key
 * 100  32  Name (Cleartext UTF8, 0 filled)
 * 132   8  Challenge respone
 * 140   1  Command (might be longer than 1 if needed)   
 * 
 * Protocol Tx:
 * Off Len
 *   0   4  Preemble "D00a" (for answer)
 *   4  32  Public Key from Rx
 *  36   8  New challenge
 *  44   1  Answer (might be longer than 1 if needed, new: c adds now hostname)
 */
bool protocolInput(uint8_t *data, size_t len, uint8_t *answer, size_t *anslen, int sourceid) {
  if((data == NULL) || (len < PROTOMINLEN) || (answer == NULL) || (*anslen < 90)) return false;
  if(!((data[0] == 'D') && (data[1] == '0') && (data[2] == '0') && (data[3] == 'r'))) return false;

  // ignore esp far for now...
  if((sourceid != 0) && (sourceid != 1)) return false;

  elapsedMillis perfMs;
  bool sigValid = false;
  bool challengeValid = false;
  String namestr = "";
  String userFlags = "";
  bool userFound = false;

  uint8_t *signature = &data[4];
  uint8_t *publicKey = &data[68];
  uint8_t *name      = &data[100];
  uint8_t *challenge = &data[132];
  uint8_t *command   = &data[140];

  answer[0] = 'D';
  answer[1] = '0';
  answer[2] = '0';
  answer[3] = 'a';
  answer[44] = 'E';
  *anslen = 45;
  memcpy(&answer[4], publicKey, 32);
  // Checks and generate new challenge
  uint8_t newChallenge[8];
  memcpy(newChallenge, challenge, 8);
  challengeValid = getChallenge(newChallenge, publicKey); 
  memcpy(&answer[36], newChallenge, 8);
  LL_Log.printf(" challengeValid %s\n", challengeValid ? "True" : "False");
  //LL_Log.printf("perf1: %d\n", (int)perfMs);

  if(command[0] == 'c') {
    // do not check signature to safe time
    answer[44] = 'c'; // getting a challenge does not require much...
    *anslen += sprintf((char *)&answer[45], "%s", hostname);
  } else {
    // Verify signature
    sigValid = Ed25519::verify(signature, publicKey, publicKey, len-68);
  //  LL_Log.printf("perf2: %d\n", (int)perfMs);
    //bool sigValid2 = edsign_verify(signature, publicKey, publicKey, len-68);
    //LL_Log.printf("perf3: %d\n", (int)perfMs);
    LL_Log.printf(" sigValid %s\n", sigValid ? "True" : "False");
    //LL_Log.printf("sigValid2 %s\n", sigValid2 ? "True" : "False");

    // Lookup public key
    char buff[4]; String msg = "";
    for(size_t i=0; i < 32; i++) {
      sprintf(buff, "%02x", (uint8_t) publicKey[i]);
      msg += buff ;
    }
    LL_Log.printf(" Pubkey: %s\n",msg.c_str());

    // Lookup user
    userFound = UserDB.findUser(msg.c_str(), namestr, userFlags);
    LL_Log.printf(" userFound %s\n", userFound ? namestr.c_str() : "False");
  //  LL_Log.printf("perf5: %d\n", (int)perfMs);  
  
    if(sigValid) { 
      if(!userFound) {
        if(command[0] == 't') {
          // If unkonwn user sends 't' it get temporarily stored for review
          memcpy(lastUnknownPublicKey, publicKey, 32);
          memcpy(lastUnknownName, name, 32);
        }  
        const char *reason = " User not found!";
        if(addAllUnknownUsers == true) {
          // a name of 32 bytes has no zero at the end, so never read further than that
          size_t nameLen = strnlen((const char *)name, 32);
          if(!nameAllowed(name, nameLen)) {
            reason = " Bad name!";
            LL_Log.println(" User not added: Bad name!");
          } else {
            char newName[33];
            memcpy(newName, name, nameLen);
            newName[nameLen] = 0;
            if(UserDB.addUser(msg.c_str(), newName, "")) {
              LL_Log.println(" User auto added.");
            } else {
              LL_Log.println(" User not added!");
            }
          }
        }
        *anslen += sprintf((char *)&answer[45], "%s", reason);
      } else {
        if(challengeValid) {
          // All others must be in database and need enough rights
          // stCOURaA
          if((command[0] == 's') && (userFlags.indexOf('s') != -1)) {
            answer[44] = 's'; 
            answer[45] = (uint8_t)('0' + doorGetDoorState()); 
            answer[46] = (uint8_t)('0' + doorGetLockState()); 
            answer[47] = (uint8_t)('0' + doorGetTrigState()); 
            answer[48] = 0; *anslen = 48;
            LL_Log.printf(" Get Status: %s\r\n", (const char *)&answer[45]);
          } else if((command[0] == 't') && (userFlags.indexOf('t') != -1)) {
            answer[44] = 't';
            LL_Log.println(" Triggered.");
            doorAction(1); // 2
          } else if((command[0] == 'C') && (userFlags.indexOf('C') != -1)) {
            answer[44] = 'C';
            LL_Log.println(" Immediately close.");
            doorAction(-1);    
          } else if((command[0] == 'O') && (userFlags.indexOf('O') != -1)) {
            answer[44] = 'O';
            LL_Log.println(" Open.");
            doorAction(1);        
          } else if((command[0] == 'U') && (userFlags.indexOf('U') != -1)) {
            answer[44] = 'U';
            LL_Log.println(" UNLOCK DEBUG. DON'T FORGET TO RESET.");
            *anslen += sprintf((char *)&answer[45], " UNLOCK DEBUG. DON'T FORGET TO RESET.");
            lanEnableWebFileEditor();
            debugUnlocked = true;
          } else if((command[0] == 'R') && (userFlags.indexOf('R') != -1)) {
            answer[44] = 'R';
            ESP.restart();
            // will this here still reached?
          } else if((command[0] == 'a') && (userFlags.indexOf('a') != -1)) {
            answer[44] = 'a';
            LL_Log.println(" Stop adding all unknown users.");
            *anslen += sprintf((char *)&answer[45], " Stop adding all unknown users.");
            addAllUnknownUsers = false;      
          } else if((command[0] == 'A') && (userFlags.indexOf('A') != -1)) {
            answer[44] = 'A';
            LL_Log.println(" Add all unknown users.");
            *anslen += sprintf((char *)&answer[45], " Add all unknown users.");
            addAllUnknownUsers = true;         
          } else if((command[0] == 'G') && (userFlags.indexOf('G') != -1)) {
            const char *refused = setRights(command, len - 140, msg, userFlags);
            if(refused == NULL) {
              answer[44] = 'G';
              LL_Log.println(" Rights set.");
              *anslen += sprintf((char *)&answer[45], " Rights set.");
            } else {
              LL_Log.printf(" Rights not set:%s\n", refused);
              *anslen += sprintf((char *)&answer[45], "%s", refused);
            }
          } else if((command[0] == 'N') && (userFlags.indexOf('G') != -1)) {
            const char *refused = setName(command, len - 140);
            if(refused == NULL) {
              answer[44] = 'N';
              LL_Log.println(" User name set.");
              *anslen += sprintf((char *)&answer[45], " User name set.");
            } else {
              LL_Log.printf(" User name not set:%s\n", refused);
              *anslen += sprintf((char *)&answer[45], "%s", refused);
            }
          } else if((command[0] == 'D') && (userFlags.indexOf('G') != -1)) {
            const char *refused = removeUser(command, len - 140, msg, userFlags);
            if(refused == NULL) {
              answer[44] = 'D';
              LL_Log.println(" User deleted.");
              *anslen += sprintf((char *)&answer[45], " User deleted.");
            } else {
              LL_Log.printf(" User not deleted:%s\n", refused);
              *anslen += sprintf((char *)&answer[45], "%s", refused);
            }
          } else if((command[0] == 'L') && (userFlags.indexOf('G') != -1)) {
            // 'L': hand out a one-time ticket for GET /userlist?t=<ticket>
            // the web page pads short commands with zero bytes to four bytes
            bool onlyL = (len >= 141) && (len <= 144);
            for(size_t i = 141; onlyL && (i < len); i++) if(data[i] != 0) onlyL = false;
            if((sourceid != 1) || !onlyL) {
              *anslen += sprintf((char *)&answer[45], " Bad request!");
            } else {
              const char *ticket = newListTicket(publicKey);
              if(ticket == NULL) {
                *anslen += sprintf((char *)&answer[45], " Busy, try again!");
              } else {
                answer[44] = 'L';
                LL_Log.println(" List ticket issued.");
                *anslen += sprintf((char *)&answer[45], " %s", ticket);
              }
            }
          } else {
            *anslen += sprintf((char *)&answer[45], " Not enough rights!");
          }
        } else {
          *anslen += sprintf((char *)&answer[45], " Invalid challenge!");
        }
      } 
    } else {
      *anslen += sprintf((char *)&answer[45], " Invalid signature!");
    } 
  }

  return true;
}  

