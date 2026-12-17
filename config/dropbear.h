/* Dropbear build options for JumpBox, used as Dropbear's localoptions.h.
 * Trimmed to Ed25519 keys, Curve25519 and ML-KEM-768 hybrid key exchange,
 * and public-key login; served in inetd mode on the channel's stream. */

/* Algorithms */
#define DROPBEAR_RSA 0
#define DROPBEAR_DSS 0
#define DROPBEAR_ECDSA 0
#define DROPBEAR_ECDH 0
#define DROPBEAR_SK_KEYS 0
#define DROPBEAR_DH_GROUP14_SHA256 0
#define DROPBEAR_DH_GROUP14_SHA1 0
#define DROPBEAR_DH_GROUP16 0
#define DROPBEAR_SNTRUP761 0
#define DROPBEAR_MLKEM768 1

/* Features */
#define DROPBEAR_X11FWD 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DO_HOST_LOOKUP 0

/* One session per process, on the stream the agent hands over */
#define INETD_MODE 1
#define NON_INETD_MODE 0
#define DROPBEAR_INETD_ANY_STREAM 1

/* Sessions run as whoever started the agent, on any system */
#define DROPBEAR_SVR_MULTIUSER 0
#define DROPBEAR_SVR_SINGLEUSER_ANY_KERNEL 1
#define DROPBEAR_SVR_CHECK_SHELLS 0
#define DROPBEAR_SVR_ANY_LOGIN_NAME 1

/* The authorised keys come from the binary itself or the command line */
#define DROPBEAR_SVR_PUBKEY_CHECK_PERMS 0

/* A new host key for each run, never written to disk */
#define DROPBEAR_DELAY_HOSTKEY 1
#define DROPBEAR_SVR_EPHEMERAL_HOSTKEY 1

/* Sessions keep the agent's PATH, which starts with JumpBox's directory, run
 * the shell the agent names, and run JumpBox's own scp for scp commands */
#define DROPBEAR_SVR_PASS_ON_PATH 1
#define DROPBEAR_SVR_SHELL_OPTION 1
#define DROPBEAR_SVR_INTERNAL_SCP 1

/* On Windows the agent gives terminal sessions their terminal through its
 * own pty command, with "-Y" */
#define DROPBEAR_SVR_TERMINAL_PROGRAM 1

/* The agent serves one session, and ends with its channel through "-X"
 * rather than waiting for a client who may be gone */
#define DROPBEAR_SVR_EXIT_WITH_LAST_CHANNEL 1
