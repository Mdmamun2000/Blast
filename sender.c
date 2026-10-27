// BLAST sender. Usage: ./sender <ip> <port> <file> <record_size> <M> [loss_rate] [dest_name]
// dest_name is the name the receiver stores the file under (default: the file's basename).
//
// The sender is a finite state machine. Each state is a composite state that also holds a
// retry counter retx <= MAX for its timer. "+" = event, "-" = action.
//
//   state       | +HDR_ACK          | +REC_MISS (current seq)            | +DISC_ACK | +TIMEOUT                          | +RECS_READY        | +other
//   ------------+-------------------+------------------------------------+-----------+-----------------------------------+--------------------+--------
//   CONNECT     | -start transfer   | discard                            | discard   | retx<MAX: -resend FILE_HDR        | -                  | discard
//               |  -> BLAST         |                                    |           | else -> FAILED                    |                    |
//   BLAST       | -                 | -                                  | -         | -                                 | -send ready recs;  | -
//               |                   |                                    |           |                                   |  all sent: -send   |
//               |                   |                                    |           |                                   |  IS_BLAST_OVER     |
//               |                   |                                    |           |                                   |  -> QUERY          |
//   QUERY       | discard           | missing: -resend them, -send new   | discard   | retx<MAX: -resend IS_BLAST_OVER   | -                  | discard
//               |                   |  IS_BLAST_OVER (stay)              |           | else -> FAILED                    |                    |
//               |                   | empty: next blast -> BLAST, or     |           |                                   |                    |
//               |                   |  last blast: -send DISCONNECT      |           |                                   |                    |
//               |                   |  -> DISCONNECT                     |           |                                   |                    |
//   DISCONNECT  | discard           | discard                            | -> DONE   | retx<MAX: -resend DISCONNECT      | -                  | discard
//               |                   |                                    |           | else -> DONE (data already safe)  |                    |
//
// "-" = the event cannot occur in that state: in BLAST the sender waits only on the disk reader
// (packets stay queued in the socket and are discarded later as stale); outside BLAST it waits
// only on the socket. Every "-send ..." with a reply expected also starts that state's timer.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <time.h>
#include <errno.h>
#include <poll.h>
#include <libgen.h>
#include <pthread.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include "blast.h"
#include "garble.h"

#define HDR_TIMEOUT_MS    1000
#define HDR_MAX_TRIES     20
#define BLAST_TIMEOUT_MS  300     // wait for REC_MISS this long before re-asking
#define QUERY_MAX_TRIES   30
#define DISC_TIMEOUT_MS   300
#define DISC_MAX_TRIES    10
#define READ_CHUNK_MAX    40      // each disk read fetches 1..READ_CHUNK_MAX records (random)

// ---- disk reader thread: file -> buffer B' ----
// B' is a ring of M record slots; record r lives in slot (r-1) % M. The reader runs
// independently of the network: it reads chunks of random size and publishes how far
// it got (avail). It may fill record r only once r <= released + M, i.e. after the
// blast that used that slot has been confirmed by an empty REC_MISS.
static struct {
    pthread_mutex_t mu; pthread_cond_t cv;
    FILE *f;
    uint8_t *ring; long cap;
    int rec_size;
    long total_recs;
    long avail;                    // records 1..avail are in B'
    long released;                 // records 1..released are confirmed; their slots can be reused
    long reads;                    // number of disk reads
} R = { .mu = PTHREAD_MUTEX_INITIALIZER, .cv = PTHREAD_COND_INITIALIZER };

static void *reader(void *arg) {
    (void)arg;
    unsigned seed = (unsigned)time(NULL) ^ (unsigned)getpid();
    long next = 1;
    while (next <= R.total_recs) {
        pthread_mutex_lock(&R.mu);
        while (next > R.released + R.cap) pthread_cond_wait(&R.cv, &R.mu);
        long room = R.released + R.cap - next + 1;
        pthread_mutex_unlock(&R.mu);

        long want = 1 + rand_r(&seed) % READ_CHUNK_MAX;
        if (want > room) want = room;
        if (want > R.total_recs - next + 1) want = R.total_recs - next + 1;
        long slot = (next - 1) % R.cap;
        if (want > R.cap - slot) want = R.cap - slot;          // a read never wraps the ring
        size_t got = fread(R.ring + slot * R.rec_size, 1, (size_t)want * R.rec_size, R.f);
        if (got == 0) { fprintf(stderr, "disk read failed\n"); exit(1); }
        long n = ((long)got + R.rec_size - 1) / R.rec_size;   // only the file's last record is short

        pthread_mutex_lock(&R.mu);
        next += n;
        R.avail = next - 1;
        R.reads++;
        pthread_cond_broadcast(&R.cv);
        pthread_mutex_unlock(&R.mu);
    }
    return NULL;
}

// block until record r has been read from disk; returns how many records are available
static long wait_avail(long r) {
    pthread_mutex_lock(&R.mu);
    while (R.avail < r) pthread_cond_wait(&R.cv, &R.mu);
    long a = R.avail;
    pthread_mutex_unlock(&R.mu);
    return a;
}

static void release_upto(long r) {
    pthread_mutex_lock(&R.mu);
    R.released = r;
    pthread_cond_broadcast(&R.cv);
    pthread_mutex_unlock(&R.mu);
}

// ---- packet builder: packs records (possibly non-contiguous) into DATA packets ----
struct hseg { uint32_t st, end; };
struct builder {
    int sock; struct sockaddr_in *dst;
    int max_recs;
    struct hseg segs[MAX_SEGS]; int nseg, nrec;
    uint8_t data[MAX_DATA_BYTES]; int dlen;
    long pkts_sent, recs_sent, partial_pkts;   // partial = fewer than max_recs records
};

static void flush_pkt(struct builder *b) {
    if (b->nrec == 0) return;
    uint8_t pkt[MAX_PKT];
    int off = 0;
    pkt[off++] = PKT_DATA;
    pkt[off++] = (uint8_t)b->nseg;
    for (int i = 0; i < b->nseg; i++) {
        struct seg s = { htonl(b->segs[i].st), htonl(b->segs[i].end) };
        memcpy(pkt + off, &s, sizeof s); off += sizeof s;
    }
    memcpy(pkt + off, b->data, b->dlen); off += b->dlen;
    for (;;) {
        ssize_t r = g_sendto(b->sock, pkt, off, 0, (struct sockaddr *)b->dst, sizeof *b->dst);
        if (r >= 0) break;
        if (errno == ENOBUFS || errno == EAGAIN) { usleep(200); continue; }
        perror("sendto"); exit(1);
    }
    b->pkts_sent++;
    b->recs_sent += b->nrec;
    if (b->nrec < b->max_recs) b->partial_pkts++;
    b->nseg = b->nrec = b->dlen = 0;
}

static void add_record(struct builder *b, uint32_t rec, const uint8_t *p, int len) {
    if (b->nrec == b->max_recs) flush_pkt(b);
    if (b->nseg > 0 && b->segs[b->nseg - 1].end + 1 == rec) {
        b->segs[b->nseg - 1].end = rec;
    } else {
        if (b->nseg == MAX_SEGS) flush_pkt(b);
        b->segs[b->nseg].st = b->segs[b->nseg].end = rec;
        b->nseg++;
    }
    memcpy(b->data + b->dlen, p, len);
    b->dlen += len; b->nrec++;
}

static off_t g_file_size;

static const uint8_t *rec_ptr(long r) { return R.ring + ((r - 1) % R.cap) * R.rec_size; }
static int rec_len(long r) {
    return r == R.total_recs ? (int)(g_file_size - (off_t)(r - 1) * R.rec_size) : R.rec_size;
}

// ---- the state machine ----
enum state { S_CONNECT, S_BLAST, S_QUERY, S_DISCONNECT, S_DONE, S_FAILED };
enum event { E_HDR_ACK, E_REC_MISS, E_DISC_ACK, E_TIMEOUT, E_RECS_READY, E_OTHER };

static struct {
    enum state st;
    int retx;                          // retries of the current state's request
    double deadline;                   // timer of the current state (monotonic seconds)
    const char *path, *fail_msg;
    int sock; struct sockaddr_in dst;
    struct file_hdr hdr;
    int rec_size, M;
    long total_recs;
    long first, last, next, avail;     // current blast Mst..Mfin; next record to send; records read
    uint32_t seq;                      // IS_BLAST_OVER query number
    int rounds;                        // retransmit rounds of the current blast
    uint8_t rbuf[MAX_PKT]; ssize_t n;  // last packet received
    struct builder b;
    pthread_t rd;
    int closed;                        // got DISCONNECT_ACK
    long resent_recs, queries, timeouts, miss_rcvd, bye_sent;
    struct timeval t0, t1;
} F;

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void start_timer(int ms) { F.deadline = now_sec() + ms / 1000.0; }

static void send_ctl(const void *p, size_t len) {
    g_sendto(F.sock, p, len, 0, (struct sockaddr *)&F.dst, sizeof F.dst);
}

// ---- events ----
static enum event classify(void) {
    uint8_t type = F.rbuf[0];
    if (type == PKT_FILE_HDR_ACK && F.n == sizeof(struct file_hdr_ack)) return E_HDR_ACK;
    if (type == PKT_DISCONNECT_ACK && F.n == sizeof(struct ctl)) return E_DISC_ACK;
    if (type == PKT_REC_MISS && F.n >= (ssize_t)sizeof(struct rec_miss)) {
        struct rec_miss *rm = (struct rec_miss *)F.rbuf;
        int nr = ntohs(rm->nranges);
        if (ntohl(rm->seq) == F.seq && F.n >= (ssize_t)(sizeof *rm + nr * sizeof(struct seg)))
            return E_REC_MISS;         // answer to the current query
    }
    return E_OTHER;                    // stale REC_MISS, duplicate ACK, malformed, unknown
}

// Wait for the next event. In BLAST the event source is the disk reader; otherwise it is
// the socket, until the state's timer expires. Discarded packets do not restart the timer.
static enum event next_event(void) {
    if (F.st == S_BLAST) { F.avail = wait_avail(F.next); return E_RECS_READY; }
    for (;;) {
        double left = F.deadline - now_sec();
        if (left <= 0) return E_TIMEOUT;
        struct pollfd p = { F.sock, POLLIN, 0 };
        int k = poll(&p, 1, (int)(left * 1000) + 1);
        if (k < 0) { if (errno == EINTR) continue; perror("poll"); exit(1); }
        if (k == 0) continue;          // re-check the deadline
        F.n = recvfrom(F.sock, F.rbuf, sizeof F.rbuf, 0, NULL, NULL);
        if (F.n < 1) continue;
        return classify();
    }
}

// ---- actions ----
static void send_hdr(void) { send_ctl(&F.hdr, sizeof F.hdr); start_timer(HDR_TIMEOUT_MS); }

static void send_query(void) {
    struct is_blast_over q = { PKT_IS_BLAST_OVER, htonl(F.seq), htonl((uint32_t)F.first), htonl((uint32_t)F.last) };
    send_ctl(&q, sizeof q);
    F.queries++;
    start_timer(BLAST_TIMEOUT_MS);
}

static void new_query(void) { F.seq++; F.retx = 0; send_query(); }

static void send_disconnect(void) {
    struct ctl bye = { PKT_DISCONNECT };
    send_ctl(&bye, sizeof bye);
    F.bye_sent++;
    start_timer(DISC_TIMEOUT_MS);
}

static void begin_blast(long first) {
    F.first = first;
    F.last = first + F.M - 1 < F.total_recs ? first + F.M - 1 : F.total_recs;
    F.next = first;
    F.rounds = 0;
    F.st = S_BLAST;
}

// FILE_HDR_ACK accepted: adopt the agreed parameters, start the disk reader, first blast
static void start_transfer(struct file_hdr_ack *ack) {
    F.rec_size = ntohs(ack->record_size);
    F.M = (int)ntohl(ack->blast_size);
    F.total_recs = (g_file_size + F.rec_size - 1) / F.rec_size;
    printf("connected: record_size=%d, M=%d, file=%lld bytes -> '%s', %ld records, loss=%.0f%%\n",
           F.rec_size, F.M, (long long)g_file_size, F.hdr.filename, F.total_recs, g_loss * 100);

    R.f = fopen(F.path, "rb");
    if (!R.f) { perror("fopen"); exit(1); }
    R.rec_size = F.rec_size;
    R.cap = F.M;
    R.total_recs = F.total_recs;
    R.ring = malloc((size_t)F.M * F.rec_size);
    if (!R.ring) { perror("malloc"); exit(1); }

    F.b.sock = F.sock; F.b.dst = &F.dst;
    F.b.max_recs = MAX_DATA_BYTES / F.rec_size < MAX_RECS_PER_PKT ? MAX_DATA_BYTES / F.rec_size
                                                                   : MAX_RECS_PER_PKT;
    gettimeofday(&F.t0, NULL);
    if (pthread_create(&F.rd, NULL, reader, NULL) != 0) { fprintf(stderr, "pthread_create failed\n"); exit(1); }
    begin_blast(1);
}

// Send the records the disk reader has made available. Whatever is ready goes out right
// away, so a packet carries anywhere from 1 to max_recs records.
static void send_ready_records(void) {
    long a = F.avail < F.last ? F.avail : F.last;
    for (; F.next <= a; F.next++) add_record(&F.b, (uint32_t)F.next, rec_ptr(F.next), rec_len(F.next));
    flush_pkt(&F.b);
}

static void resend_missing(struct rec_miss *rm) {
    int nr = ntohs(rm->nranges);
    for (int i = 0; i < nr; i++) {
        struct seg s;
        memcpy(&s, F.rbuf + sizeof *rm + i * sizeof s, sizeof s);
        long st_r = ntohl(s.st_rec), en_r = ntohl(s.end_rec);
        if (st_r < F.first) st_r = F.first;
        if (en_r > F.last) en_r = F.last;
        for (long r = st_r; r <= en_r; r++) {
            add_record(&F.b, (uint32_t)r, rec_ptr(r), rec_len(r));
            F.resent_recs++;
        }
    }
    flush_pkt(&F.b);
}

static void fail(const char *msg) { F.fail_msg = msg; F.st = S_FAILED; }

// ---- state handlers: one per state, each handles every event ----
static void in_connect(enum event e) {
    switch (e) {
    case E_HDR_ACK: {
        struct file_hdr_ack *ack = (struct file_hdr_ack *)F.rbuf;
        if (ack->status != 0) fail("receiver rejected the transfer");
        else start_transfer(ack);                                  // -> BLAST
        break;
    }
    case E_TIMEOUT:
        if (++F.retx < HDR_MAX_TRIES) send_hdr();
        else fail("no FILE_HDR_ACK, giving up");
        break;
    default: break;                                                // discard
    }
}

static void in_blast(enum event e) {
    if (e != E_RECS_READY) return;
    send_ready_records();
    if (F.next > F.last) { new_query(); F.st = S_QUERY; }          // whole blast sent
}

static void in_query(enum event e) {
    switch (e) {
    case E_REC_MISS: {
        struct rec_miss *rm = (struct rec_miss *)F.rbuf;
        F.miss_rcvd++;
        if (ntohs(rm->nranges) > 0) {                              // records missing: resend, ask again
            F.rounds++;
            resend_missing(rm);
            new_query();
            break;
        }
        release_upto(F.last);              // blast confirmed: its B' slots may be refilled from disk
        printf("blast %ld-%ld done (%d retransmit rounds)\n", F.first, F.last, F.rounds);
        if (F.last < F.total_recs) {
            begin_blast(F.last + 1);                               // -> BLAST
        } else {
            gettimeofday(&F.t1, NULL);
            F.retx = 0;
            send_disconnect();
            F.st = S_DISCONNECT;
        }
        break;
    }
    case E_TIMEOUT:
        F.timeouts++;
        if (++F.retx < QUERY_MAX_TRIES) send_query();              // same seq
        else fail("receiver not responding, giving up");
        break;
    default: break;                                                // discard
    }
}

static void in_disconnect(enum event e) {
    switch (e) {
    case E_DISC_ACK: F.closed = 1; F.st = S_DONE; break;
    case E_TIMEOUT:
        // Every record is already confirmed, so the transfer succeeded even if the
        // DISCONNECT_ACK never arrives; after DISC_MAX_TRIES we just leave.
        if (++F.retx < DISC_MAX_TRIES) send_disconnect();
        else F.st = S_DONE;
        break;
    default: break;                                                // discard
    }
}

int main(int argc, char **argv) {
    if (argc < 6 || argc > 8) {
        fprintf(stderr, "usage: %s <ip> <port> <file> <record_size> <M> [loss_rate] [dest_name]\n", argv[0]);
        return 1;
    }
    F.path = argv[3];
    int rec_size = atoi(argv[4]);
    int M = atoi(argv[5]);
    garble_init(argc >= 7 ? atof(argv[6]) : 0.0, (unsigned)time(NULL) ^ getpid());
    if (rec_size != 256 && rec_size != 512 && rec_size != 1024) {
        fprintf(stderr, "record_size must be 256, 512 or 1024\n"); return 1;
    }
    if (M < MIN_M || M > MAX_M) { fprintf(stderr, "M must be in %d..%d\n", MIN_M, MAX_M); return 1; }
    struct stat st;
    if (stat(F.path, &st) < 0 || st.st_size == 0) { fprintf(stderr, "cannot read file (or empty)\n"); return 1; }
    g_file_size = st.st_size;

    F.sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (F.sock < 0) { perror("socket"); return 1; }
    F.dst.sin_family = AF_INET;
    F.dst.sin_port = htons(atoi(argv[2]));
    if (inet_pton(AF_INET, argv[1], &F.dst.sin_addr) != 1) { fprintf(stderr, "bad ip\n"); return 1; }

    F.hdr.type = PKT_FILE_HDR;
    F.hdr.file_size = htonl((uint32_t)st.st_size);
    F.hdr.record_size = htons((uint16_t)rec_size);
    F.hdr.blast_size = htonl((uint32_t)M);
    if (argc == 8) {
        strncpy(F.hdr.filename, argv[7], MAX_NAME - 1);
    } else {
        char *tmp = strdup(F.path);
        strncpy(F.hdr.filename, basename(tmp), MAX_NAME - 1);
        free(tmp);
    }

    // initial transition: -send FILE_HDR, -start timer -> CONNECT
    F.st = S_CONNECT;
    send_hdr();

    while (F.st != S_DONE && F.st != S_FAILED) {
        enum event e = next_event();
        switch (F.st) {
        case S_CONNECT:    in_connect(e); break;
        case S_BLAST:      in_blast(e); break;
        case S_QUERY:      in_query(e); break;
        case S_DISCONNECT: in_disconnect(e); break;
        default: break;
        }
    }
    if (F.st == S_FAILED) { fprintf(stderr, "%s\n", F.fail_msg); return 1; }

    pthread_join(F.rd, NULL);
    fclose(R.f);
    double secs = (F.t1.tv_sec - F.t0.tv_sec) + (F.t1.tv_usec - F.t0.tv_usec) / 1e6;

    if (F.closed) printf("disconnected cleanly (%ld DISCONNECT sent)\n", F.bye_sent);
    else printf("no DISCONNECT_ACK after %ld tries; all data was already confirmed, exiting\n", F.bye_sent);
    printf("---- stats ----\n");
    printf("data packets sent: %ld, records resent: %ld\n", F.b.pkts_sent, F.resent_recs);
    printf("records per packet: avg %.2f (max %d), partial packets: %ld, disk reads: %ld\n",
           (double)F.b.recs_sent / F.b.pkts_sent, F.b.max_recs, F.b.partial_pkts, R.reads);
    printf("IS_BLAST_OVER sent: %ld, REC_MISS received: %ld, timeouts: %ld\n", F.queries, F.miss_rcvd, F.timeouts);
    printf("packets dropped by garbler (sender side): %ld of %ld\n", g_dropped, g_attempted);
    printf("time %.3f s, throughput %.2f Mbit/s\n", secs, g_file_size * 8.0 / secs / 1e6);
    return 0;
}
