#include <stdio.h>
#include <stdlib.h>
#include <string.h> // strlen, strstr, strcmp
#include <unistd.h> // getopt
#include <getopt.h> // getopt_long
#include <fcntl.h>    // open()
#include <sys/stat.h> // struct stat, fstat()
#include <sys/mman.h> // mmap(), munmap()
#include <pthread.h> // pthread_create(), pthread_join()
#include <errno.h> // errno, ERANGE
#include <stdint.h> // SIZE_MAX


// for each chunk
struct chunk_data {
    size_t id;
    off_t offset;
    size_t length;
};

struct queue_node {
    struct chunk_data chunk;
    struct queue_node *next;
};

struct chunk_queue {
    struct queue_node *head;
    struct queue_node *tail;
    int done;

    size_t count;
    size_t capacity;

    pthread_mutex_t lock;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
};

// for worker threads
struct shared_data {
    int fd;
    off_t file_size;
    long page_size;
    char *mode;
    char *val1;
    char *val2;
    struct chunk_queue queue;
    size_t next_chunk;
    off_t next_offset;
    pthread_mutex_t output_lock;
    pthread_cond_t output_ready;
};

void print_usage() {
    printf("psed: [option] [val1] [val2] [file]\n");
}

// Translation for worker threads
void translation_buffer(char *chunk, size_t length, char *val1, char *val2, char *output) {
    for (size_t i = 0; i < length; i++) {
        int found = 0;
        for (int j = 0; val1[j] != '\0'; j++) {
            if (chunk[i] == val1[j]) {
                output[i] = val2[j];
                found = 1;
                break;
            }
        }
        if (found == 0) {
            output[i] = chunk[i];
        }
    }
}

// Find possible substitution matches
void find_matches(char *data, size_t length, size_t available, char *val1, char *matches) {
    size_t val1_len = strlen(val1);
    for (size_t i = 0; i < length; i++) {
        if (val1_len <= available - i && memcmp(data + i, val1, val1_len) == 0) {
            matches[i] = 1;
        } 
        else 
        {
            matches[i] = 0;
        }
    }
}
// Add a chunk to the queue
void enqueue(struct chunk_queue *queue, struct chunk_data chunk) {
    struct queue_node *node = malloc(sizeof(struct queue_node));

    if (node == NULL) {
        fprintf(stderr, "psed: memory allocation failed\n");
        exit(1);
    }

    node->chunk = chunk;
    node->next = NULL;
    pthread_mutex_lock(&queue->lock);
    // Wait if the queue is full
    while (queue->count == queue->capacity) {
        pthread_cond_wait(&queue->not_full, &queue->lock);
    }

    if (queue->tail == NULL) {
        queue->head = node;
        queue->tail = node;
    } 
    else {
        queue->tail->next = node;
        queue->tail = node;
    }
    queue->count++;
    pthread_cond_signal(&queue->not_empty);
    pthread_mutex_unlock(&queue->lock);
 
}

int dequeue(struct chunk_queue *queue, struct chunk_data *chunk) {
    pthread_mutex_lock(&queue->lock);
    // Wait if the queue is empty and the producer is not done
    while (queue->head == NULL && queue->done == 0) {
        pthread_cond_wait(&queue->not_empty, &queue->lock);
    }

    // No more chunks to process
    if (queue->head == NULL && queue->done == 1) {
        pthread_mutex_unlock(&queue->lock);
        return 0;
    }

    struct queue_node *node = queue->head;
    *chunk = node->chunk;
    queue->head = node->next;

    // If the queue becomes empty
    if (queue->head == NULL) {
        queue->tail = NULL;
    }

    queue->count--;

    pthread_cond_signal(&queue->not_full);
    pthread_mutex_unlock(&queue->lock);

    free(node);
    return 1;
}
// Worker thread
void *worker(void *arg) {
    struct shared_data *shared = arg;
    struct chunk_data chunk;

    while (dequeue(&shared->queue, &chunk)) {

        // Calculate page-aligned offset
        off_t aligned_offset = chunk.offset - (chunk.offset % shared->page_size);
        size_t difference = chunk.offset - aligned_offset;

        size_t available = chunk.length;

        // Extra bytes needed for substitution across chunk boundaries
        if (strcmp(shared->mode, "substitution") == 0) {
            size_t lookahead = strlen(shared->val1) - 1;

            // Do not read beyond the end of the file
            if (lookahead > (size_t)(shared->file_size - chunk.offset) - chunk.length) {
                lookahead = (size_t)(shared->file_size - chunk.offset) - chunk.length;
            }
            available += lookahead;
        }

        size_t map_size = available + difference;

        char *filestart = mmap(NULL,
                               map_size,
                               PROT_READ,
                               MAP_PRIVATE,
                               shared->fd,
                               aligned_offset);

        if (filestart == MAP_FAILED) {
            fprintf(stderr, "psed: mmap failed\n");
            exit(1);
        }

        // Start of the actual chunk
        char *data = filestart + difference;

        if (strcmp(shared->mode, "translation") == 0) {
            char *output = malloc(chunk.length);

            if (output == NULL) {
                munmap(filestart, map_size);
                fprintf(stderr, "psed: memory allocation failed\n");
                exit(1);
            }

            translation_buffer(data, chunk.length, shared->val1, shared->val2, output);

            // Wait for the correct output order
            pthread_mutex_lock(&shared->output_lock);
            while (chunk.id != shared->next_chunk) {
                pthread_cond_wait(&shared->output_ready, &shared->output_lock);
            }
            fwrite(output, 1, chunk.length, stdout);
            shared->next_chunk++;

            pthread_cond_broadcast(&shared->output_ready);
            pthread_mutex_unlock(&shared->output_lock);

               free(output);

            } else {

                char *matches = malloc(chunk.length);

                if (matches == NULL) {
                    munmap(filestart, map_size);
                    fprintf(stderr, "psed: memory allocation failed\n");
                    exit(1);
                }

                find_matches(data, chunk.length, available, shared->val1, matches);

                // Wait for the correct output order
                pthread_mutex_lock(&shared->output_lock);

                while (chunk.id != shared->next_chunk) {
                    pthread_cond_wait(&shared->output_ready, &shared->output_lock);
                }

                size_t val1_len = strlen(shared->val1);
                size_t val2_len = strlen(shared->val2);

                size_t i = 0;

                while (i < chunk.length) {

                    // Skip characters already consumed by a previous match
                    if (chunk.offset + (off_t)i < shared->next_offset) {
                        i++;
                        continue;
                    }

                    if (matches[i] == 1) {
                        fwrite(shared->val2, 1, val2_len, stdout);
                        shared->next_offset = chunk.offset + i + val1_len;
                        i += val1_len;
                    } 
                    else 
                    {
                        // Find consecutive unchanged characters
                        size_t start = i;
                        while (i < chunk.length && matches[i] == 0) {
                            i++;
                        }
                        fwrite(data + start, 1, i - start, stdout);
                        shared->next_offset = chunk.offset + i;
                    }
                }
                shared->next_chunk++;

                pthread_cond_broadcast(&shared->output_ready);
                pthread_mutex_unlock(&shared->output_lock);

                free(matches);
            }

            munmap(filestart, map_size);
                }
                return NULL;
            }
int main(int argc, char *argv[]) {

    int c;
    char *mode = NULL;
    int help = 0;
    size_t chunk_size = 16000;

    static struct option long_options[] = {
        {"help", no_argument, 0, 'h'},
        {0, 0, 0, 0}
    };

    while ((c = getopt_long(argc, argv, "m:s:h", long_options, NULL)) != -1) {
        switch (c) {
        case 'm':

            // More than one -m was given
            if (mode != NULL) {
                print_usage();
                return 1;
            }

            mode = optarg;
            break;

        case 's': {
            char *end;
            errno = 0;

            unsigned long value = strtoul(optarg, &end, 10);

            if (optarg[0] < '0' || optarg[0] > '9' ||
                *end != '\0' || errno == ERANGE ||
                value == 0 || value > SIZE_MAX) {
                print_usage();
                return 1;
            }

            chunk_size = (size_t)value;
            break;
        }

        break;
        case 'h':
            help = 1;
            break;

        case '?':
            return 1;

        default:
            print_usage();
            return 1;
        }
    }
    // -h or --help
    if (help) {
        if (mode != NULL) {
            print_usage();
            return 1;
        }

        printf("Usage: psed [-s chunk_size] [-m mode] [val1] [val2] [file]\n");
        printf("-s  chunk size in bytes\n");
        printf("-m  substitution or translation. Default: substitution.\n");

        return 0;
    }

    // Substitution by default
    if (mode == NULL) {
        mode = "substitution";
    }
    int remaining = argc - optind;

    if (remaining != 3) {
        print_usage();
        return 1;
    }

    char *val1 = argv[optind];
    char *val2 = argv[optind + 1];
    char *filename = argv[optind + 2];
    
    if (strcmp(mode, "translation") == 0) {
        if (strlen(val1) != strlen(val2)) {
            printf("psed: Translation strings not equal length\n");
            return 1;
        }

    } else if (strcmp(mode, "substitution") != 0) {
        printf("psed: unknown mode detected\n");
        printf("mode must be \"substitution\" or \"translation\"\n");
        return 1;
    }

    if (strcmp(mode, "substitution") == 0 && strlen(val1) == 0) {
        print_usage();
        return 1;
    }
    // printf("Mode: %s\n", mode);
    // printf("Chunk size: %zu\n", chunk_size);
    // printf("Val1: %s\n", val1);
    // printf("Val2: %s\n", val2);
    // printf("Filename: %s\n", filename);

    // Open the input file
    int fd = open(filename, O_RDONLY); // read only mode

    if (fd == -1) {
        printf("psed: cannot open file\n");
        return 1;
    }
    // Get information about the input file
    struct stat sb;

    if (fstat(fd, &sb) == -1) {
        printf("Cannot get file size\n");
        close(fd);
        return 1;
    }
    off_t file_size = sb.st_size; // Reference: p4demo.c 
    
    // Empty file
    if (file_size == 0) {
        close(fd);
        return 0;
    }
    // Get the system's page size
    long page_size = sysconf(_SC_PAGE_SIZE);

    if (page_size <= 0) {
        close(fd);
        return 1;
    }
    // Get the number of available processors
    long num_threads = sysconf(_SC_NPROCESSORS_ONLN);

    if (num_threads <= 0) {
        num_threads = 1;
    }
    struct shared_data shared;

    shared.fd = fd;
    shared.file_size = file_size;
    shared.page_size = page_size;
    shared.mode = mode;
    shared.val1 = val1;
    shared.val2 = val2;

    // for the shared queue
    shared.queue.head = NULL;
    shared.queue.tail = NULL;
    shared.queue.done = 0;
    shared.queue.count = 0;
    shared.queue.capacity = num_threads;

    pthread_mutex_init(&shared.queue.lock, NULL);
    pthread_cond_init(&shared.queue.not_empty, NULL);
    pthread_cond_init(&shared.queue.not_full, NULL);

    // For ordered output
    shared.next_chunk = 0;
    shared.next_offset = 0;

    pthread_mutex_init(&shared.output_lock, NULL);
    pthread_cond_init(&shared.output_ready, NULL);

    pthread_t threads[num_threads];


    // Create worker threads
    for (long i = 0; i < num_threads; i++) {
        if (pthread_create(&threads[i], NULL, worker, &shared) != 0) {
            fprintf(stderr, "psed: cannot create thread\n");
            exit(1);
        }
    }
    
    // Produce chunks
    size_t chunk_id = 0;

    for (off_t offset = 0; offset < file_size;) {

        size_t current_size = chunk_size;

        if (file_size - offset < current_size) {
            current_size = file_size - offset;
        }

        struct chunk_data chunk;

        chunk.id = chunk_id;
        chunk.offset = offset;
        chunk.length = current_size;

        enqueue(&shared.queue, chunk);

        chunk_id++;
        offset += current_size;
    }
    // Notify workers that all chunks have been produced
    pthread_mutex_lock(&shared.queue.lock);
    shared.queue.done = 1;
    pthread_cond_broadcast(&shared.queue.not_empty);
    pthread_mutex_unlock(&shared.queue.lock);

    // Wait for worker threads to finish
    for (long i = 0; i < num_threads; i++) {
        pthread_join(threads[i], NULL);
    }
    
    // printf("File descriptor: %d\n", fd);
    // printf("File size: %lld bytes\n", (long long)file_size);
    // printf("Chunk size: %zu bytes\n", chunk_size);
    pthread_mutex_destroy(&shared.queue.lock);
    pthread_cond_destroy(&shared.queue.not_empty);
    pthread_cond_destroy(&shared.queue.not_full);
    pthread_mutex_destroy(&shared.output_lock);
    pthread_cond_destroy(&shared.output_ready);
    
    close(fd);

    return 0;
    }
    

        