# Project 4 - Parallel Stream Editor (psed)

## Implementation Approach

I started with translation, substitution, and command-line argument handling parts from previous wsed program.

I divide the file into chunks and use mmap() and munmap() to access and release each mapped region. I use sysconf() to determine the number of worker threads based on the available processors.

I used a producer-consumer model with a linked-list queue. The main thread adds chunks to the queue, and worker threads retrieve and process them. The queue capacity is based on the number of threads to limit memory usage. Mutexes and condition variables are used for synchronization.

For substitution, I map additional bytes to handle matches across chunk boundaries and keep track of characters already consumed by previous matches. Each chunk has an ID to maintain the original output order.

## Function Outline

- `print_usage()` - Prints the expected command-line format.
- `translation_buffer()` - Translates characters and stores the result in an output buffer.
- `find_matches()` - Finds possible substitution matches, including matches that extend across chunk boundaries.
- `enqueue()` - Adds a chunk to the queue and waits if the queue is full.
- `dequeue()` - Removes a chunk from the queue and waits if the queue is empty and the producer is not done.
- `worker()` - Retrieves chunks, maps file regions, performs translation or substitution, prints the output in order, and releases memory.
- `main()` - Handles arguments, initializes shared data, creates worker threads, produces chunks, joins threads, and releases resources.

## Testing

I tested both modes with different chunk sizes and compared the output against sed and tr. I also tested execution time and memory usage with a 10 GB sparse file.

## References

- Supplementary project and lecture files: `wsed.c` (Project 1), `p4demo.c`, `pc.c`, `pc_single_cv.c`, `join.c`, `join_modular.c`, and `common_threads.h`.
- Man pages: `open()`, `fstat()`, `mmap()`, `munmap()`, `sysconf()`, `memcmp()`, `fwrite()`, `strtoul()`, and `getopt_long()`.
- Pthread man pages: `pthread_mutex_lock()`, `pthread_mutex_unlock()`, `pthread_mutex_destroy()`, `pthread_cond_init()`, `pthread_cond_broadcast()`, and `pthread_cond_destroy()`.
- OSTEP and professor's lecture slides.

## AI Assistance

I used ChatGPT to clarify concepts (especially around organizing worker threads and thread synchronization), assist with parts of the implementation and testing. Some of my prompts are paraphrased below.

### 1. Memory Mapping

I wasn't sure how to handle cases where the chunk size was different from the system's page size. I asked ChatGPT for help calculating the aligned offset and accessing the actual starting point of each chunk.

Paraphrased prompt: How to handle chunk sizes that are not multiples of the page size?

### 2. Substitution Across Chunk Boundaries

I had trouble figuring out how to handle a search string that falls between two chunks. For example, with a chunk size of 3, the word `super` could be split into `sup` and `er`. I asked ChatGPT for help with coming up with the lookahead logic and avoiding overlapping substitutions when characters have already been consumed by a match in a previous chunk.

Paraphrased prompt: How to handle a match split between two chunks and skip characters already consumed?

### 3. Thread Synchronization

I used `pc.c` as a reference for the producer-consumer model. I discussed with ChatGPT how to determine the queue capacity without hardcoding a value and how to maintain the original output order.

### 4. Testing

I also used ChatGPT for testing since I wasn't sure how to check memory usage and make sure my code worked correctly with large files.

Paraphrased prompt: How to check output correctness and memory usage with large files?
