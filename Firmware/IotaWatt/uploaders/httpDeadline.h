#pragma once
// STEADFAST P0-6 (F-H9): the longest an uploader waits for one HTTP transaction (lookup, connect, send,
// reply) before it abandons it, releases the shared HTTP token and backs off. The transport times out
// a silent server after its own 3 s, but not a lookup or a connect: those lasted until lwIP gave up
// (minutes for an unanswered SYN), or for ever, while the other uploaders waited for the token and
// WiFiService restarted the unit at 900 s. 60 s covers lwIP's DNS retries (about 20 s) and a slow post.
#define HTTP_REQUEST_DEADLINE_MS 60000UL
