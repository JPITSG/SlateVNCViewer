#pragma once
#include "shell.hpp"
#include "socket.hpp"
#include "store.hpp"

namespace slate {
// Opens a window for the connection, which has its own thread. A server that called
// this PC comes with its connection.
void openSession(const Profile&, Credentials login = {}, std::shared_ptr<Socket> incoming = {});
int openSessions();
bool activeSessions(); // Also those that are still closing.
bool sessionOpen(const Text& id);
bool raiseSession(const Text& id); // Brings the window for this saved connection to the front.
void closeSessions();
// What the menu for the picture quality offers, and what a choice from it changes.
std::vector<Item> pictureChoices(const Profile&);
bool choosePicture(Profile&, int choice);
// Returns once the last one has closed.
void waitForSessions();
} // namespace slate
