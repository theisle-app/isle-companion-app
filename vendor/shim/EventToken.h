/* Minimal stand-in for the Windows SDK's EventToken.h, which MinGW-w64 does not ship. Same layout as the SDK. */
#ifndef __eventtoken_h__
#define __eventtoken_h__
typedef struct EventRegistrationToken { __int64 value; } EventRegistrationToken;
#endif
