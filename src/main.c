#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef N_WORDS
#define N_WORDS 100000
#endif
#ifndef N_DELETES
#define N_DELETES 1
#endif

// garbage register (more like arena but buh)
int gr(void *ptr) {
  static void **gr_reg = NULL;
  static size_t gr_len = 0;
  if (ptr) {
    void **new_gr = realloc(gr_reg, (gr_len + 1) * sizeof(*gr_reg));
    if (new_gr) {
      gr_reg = new_gr;
      gr_reg[gr_len++] = ptr;
      return 1;
    }
    return -1;
  } else {
    for (size_t i = 0; i < gr_len; i++)
      free(gr_reg[i]);
    free(gr_reg);
    gr_reg = NULL;
    gr_len = 0;
    return 0;
  }
}

typedef struct {
  uint64_t length;    // the number of words in the lis
  char *words;        // the words seperated by \0
  uint64_t data_size; // the size of *words in bytes
  uint64_t *indices;  // list of word indices in *words
} WordList;

typedef struct {
  WordList words;     // the wordlist
  int cache_distance; // the maximum delete distance
  uint64_t dict_size; // the number of words
  uint64_t *dict;     // a dictionary holding a cconsecutive word hashes and the
                      // hashes of their deletes from most used word. i.e
                      // from distance=0 to distance=cache_distance
  uint64_t *map;      // map of word indices to start index in the dictionary

  // a map of delete hash -> index in dict for faster access
  uint64_t table_size;
  uint64_t *table_keys;
  uint32_t *table_values;
  uint8_t *table_dists;

} DeletesMap;

const uint64_t deletes_magic = 0xcbf29ce484222326ULL;
struct deletes_header {
  uint64_t magic;
  uint64_t size_words, size_indices, size_map, size_dict, size_table;
  uint64_t n_words;
  int cache_distance;
};

uint64_t hash_string(const char *str, const int *skip) {
  uint64_t hash = 0xcbf29ce484222325ULL;
  uint64_t prime = 0x100000001b3ULL;
  for (unsigned idx = 0; str[idx]; idx++) {
    if (skip) {
      int do_skip = 0;
      for (int sk = 0; skip[sk] != -1; sk++)
        if ((unsigned)skip[sk] == idx) {
          do_skip = 1;
          break;
        }
      if (do_skip)
        continue;
    }
    unsigned char c = str[idx];
    if (c >= 'A' && c <= 'Z')
      c += 32;
    hash ^= c;
    hash *= prime;
  }
  return hash;
}

uint64_t comb(uint64_t n, uint64_t r) {
  if (r > n)
    return 0;
  if (r == 0 || r == n)
    return 1;
  if (r > n / 2)
    r = n - r;
  uint64_t res = 1;
  for (uint64_t i = 1; i <= r; i++) {
    res *= n - i + 1;
    res /= i;
  }
  return res;
}

// load n_words from the word list
WordList load_words(const char *path, size_t n_words) {
  FILE *f = fopen(path, "r");
  if (!f) {
    perror("Dictionary error");
    exit(1);
  }
  fseek(f, 0, SEEK_END);
  size_t file_size = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *start = malloc(file_size + 1);
  assert(gr(start));
  uint64_t *indices = malloc((n_words + 1) * sizeof(uint64_t));
  assert(gr(indices));
  indices[0] = 0;
  fread(start, 1, file_size, f);
  start[file_size] = '\0';
  char *ptr = start;
  size_t word_index = 0;
  while (word_index < n_words && (ptr = strchr(ptr, '\n')) != NULL) {
    *ptr = '\0';
    indices[++word_index] = ++ptr - start;
  }
  indices[word_index] = 0;
  fclose(f);
  return (WordList){word_index, start, file_size + 1, indices};
}

// guess how many deletes str will create
int count_deletes(const char *str, int cache_distance) {
  int len = strlen(str);
  int sum = 0;
  for (int i = 0; i <= cache_distance; i++)
    sum += (int)comb(len, i);
  return sum;
}

// find the hashes of the deletes of word and insert them in dict
// we find all possible combinations of the word removing n<=cache_distance
// letters
int find_deletes(uint64_t *dict, const char *word, int cache_distance) {
  int len = strlen(word);
  size_t dict_idx = 0;
  int skips[cache_distance + 1];
  dict[dict_idx++] = hash_string(word, NULL);
  for (int r = 1; r <= cache_distance && r < len; r++) {
    for (int j = 0; j < r; j++)
      skips[j] = j;
    skips[r] = -1;
    while (1) {
      dict[dict_idx++] = hash_string(word, skips);
      int i = r - 1;
      while (i >= 0 && skips[i] >= len - r + i)
        i--;
      if (i < 0)
        break;
      skips[i]++;
      for (int j = i + 1; j < r; j++)
        skips[j] = skips[j - 1] + 1;
    }
  }
  return dict_idx;
}

// save the deletes map
int dump_deletes(DeletesMap d, const char *path) {
  struct deletes_header h = {deletes_magic,
                             d.words.data_size,
                             d.words.length * sizeof(uint64_t),
                             (d.words.length + 1) * sizeof(uint64_t),
                             d.dict_size * sizeof(uint64_t),
                             d.table_size,
                             d.words.length,
                             d.cache_distance};
  FILE *f = fopen(path, "wb");
  if (!f)
    return -1;
  fwrite(&h, 1, sizeof(h), f);
  fwrite(d.words.words, 1, h.size_words, f);
  fwrite(d.words.indices, 1, h.size_indices, f);
  fwrite(d.map, 1, h.size_map, f);
  fwrite(d.dict, 1, h.size_dict, f);
  fwrite(d.table_keys, sizeof(uint64_t), d.table_size, f);
  fwrite(d.table_values, sizeof(uint32_t), d.table_size, f);
  fwrite(d.table_dists, sizeof(uint8_t), d.table_size, f);
  fclose(f);
  return 0;
}

// load the deletes map
int load_deletes(DeletesMap *d, const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return -2;
  struct deletes_header h;
  if (fread(&h, sizeof(h), 1, f) != 1 || h.magic != deletes_magic) {
    fclose(f);
    return -10;
  }
  d->cache_distance = h.cache_distance;
  d->words.length = h.n_words;
  d->dict_size = h.size_dict / sizeof(uint64_t);
  d->table_size = h.size_table;
  d->words.words = malloc(h.size_words);
  assert(gr(d->words.words));
  fread(d->words.words, 1, h.size_words, f);
  d->words.indices = malloc(h.size_indices);
  assert(gr(d->words.indices));
  fread(d->words.indices, 1, h.size_indices, f);
  d->map = malloc(h.size_map);
  assert(gr(d->map));
  fread(d->map, 1, h.size_map, f);
  d->dict = malloc(h.size_dict);
  assert(gr(d->dict));
  fread(d->dict, 1, h.size_dict, f);
  d->table_keys = malloc(d->table_size * sizeof(uint64_t));
  assert(gr(d->table_keys));
  fread(d->table_keys, sizeof(uint64_t), d->table_size, f);
  d->table_values = malloc(d->table_size * sizeof(uint32_t));
  assert(gr(d->table_values));
  fread(d->table_values, sizeof(uint32_t), d->table_size, f);
  d->table_dists = malloc(d->table_size * sizeof(uint8_t));
  assert(gr(d->table_dists));
  fread(d->table_dists, sizeof(uint8_t), d->table_size, f);
  fclose(f);
  return 0;
}

// compute the deletesmap for the given word list
DeletesMap create_deletes(WordList words, int cache_distance) {
  uint64_t dict_elements = 0;
  for (size_t i = 0; i < words.length; i++)
    dict_elements +=
        count_deletes(&words.words[words.indices[i]], cache_distance);
  uint64_t *dict = calloc(dict_elements + 1, sizeof(uint64_t));
  assert(gr(dict));
  uint64_t *dict_ptr = dict;
  uint64_t *map = calloc(words.length + 1, sizeof(uint64_t));
  assert(gr(map));
  for (size_t i = 0; i < words.length; i++) {
    map[i] = dict_ptr - dict;
    dict_ptr +=
        find_deletes(dict_ptr, &words.words[words.indices[i]], cache_distance);
  }
  map[words.length] = dict_ptr - dict;
  uint64_t table_size = dict_elements * 2;
  uint64_t *table_keys = calloc(table_size, sizeof(uint64_t));
  assert(gr(table_keys));
  uint32_t *table_values = malloc(table_size * sizeof(uint32_t));
  assert(gr(table_values));
  uint8_t *table_dists = malloc(table_size * sizeof(uint8_t));
  assert(gr(table_dists));
  for (size_t i = 0; i < table_size; i++) {
    table_values[i] = 0xFFFFFFFF;
    table_dists[i] = 0xFF;
  }

  for (size_t i = 0; i < words.length; i++) {
    int len = strlen(&words.words[words.indices[i]]);
    for (uint64_t j = map[i]; j < map[i + 1]; j++) {
      uint64_t hash = dict[j];
      int dist = 0;
      uint64_t next = comb(len, 0);
      while (j - map[i] >= next && dist < cache_distance) {
        dist++;
        next += comb(len, dist);
      }
      uint64_t pos = hash % table_size;
      while (table_keys[pos] != 0 && table_keys[pos] != hash)
        pos = (pos + 1) % table_size;
      if (table_keys[pos] == 0 || dist < table_dists[pos]) {
        table_keys[pos] = hash;
        table_values[pos] = i;
        table_dists[pos] = dist;
      }
    }
  }
  return (DeletesMap){
      words,      cache_distance, dict_elements + 1, dict,       map,
      table_size, table_keys,     table_values,      table_dists};
}

uint64_t guess_word_from_deletes(DeletesMap d, char *word, uint8_t *distance) {
  size_t word_len = strlen(word);
  uint64_t n_input_deletes = count_deletes(word, d.cache_distance);
  uint64_t *input_deletes = calloc(n_input_deletes, sizeof(uint64_t));
  find_deletes(input_deletes, word, d.cache_distance);
  uint64_t found = d.words.length;
  int found_dist = d.cache_distance + 1;
  int in_dist = 0;
  uint64_t next_in = comb(word_len, 0);
  for (size_t k = 0; k < n_input_deletes; k++) {
    if (k >= next_in) {
      in_dist++;
      next_in += comb(word_len, in_dist);
    }
    uint64_t hash = input_deletes[k];
    uint64_t pos = hash % d.table_size;
    while (d.table_keys[pos] != 0) {
      if (d.table_keys[pos] == hash) {
        int total = d.table_dists[pos] + in_dist;
        if (total < found_dist ||
            (total == found_dist && d.table_values[pos] < found)) {
          found = d.table_values[pos];
          found_dist = total;
        }
        break;
      }
      pos = (pos + 1) % d.table_size;
    }
  }
  free(input_deletes);
  if (distance)
    *distance = found_dist;
  return found;
}

int load_file(DeletesMap *d, const char *wl, size_t n, int dist) {
  char bin[256];
  snprintf(bin, sizeof(bin), "%s.bin", wl);
  if (load_deletes(d, bin) == 0 && d->words.length <= n &&
      d->cache_distance == dist)
    return 0;
  *d = create_deletes(load_words(wl, n), dist);
  return dump_deletes(*d, bin);
}

typedef enum { CASE_LOWER, CASE_UPPER, CASE_TITLE, CASE_OTHER } WordCase;
WordCase detect_case(const char *w) {
  int up = 0, lo = 0;
  for (int i = 0; w[i]; i++) {
    if (w[i] >= 'A' && w[i] <= 'Z')
      up = 1;
    else if (w[i] >= 'a' && w[i] <= 'z')
      lo = 1;
  }
  if (!up)
    return CASE_LOWER;
  if (!lo)
    return CASE_UPPER;
  if (w[0] >= 'A' && w[0] <= 'Z') {
    for (int i = 1; w[i]; i++)
      if (w[i] >= 'A' && w[i] <= 'Z')
        return CASE_OTHER;
    return CASE_TITLE;
  }
  return CASE_OTHER;
}
void apply_case(char *w, WordCase c) {
  if (c == CASE_LOWER)
    for (int i = 0; w[i]; i++) {
      if (w[i] >= 'A' && w[i] <= 'Z')
        w[i] += 32;
    }
  else if (c == CASE_UPPER)
    for (int i = 0; w[i]; i++) {
      if (w[i] >= 'a' && w[i] <= 'z')
        w[i] -= 32;
    }
  else if (c == CASE_TITLE) {
    if (w[0] >= 'a' && w[0] <= 'z')
      w[0] -= 32;
    for (int i = 1; w[i]; i++)
      if (w[i] >= 'A' && w[i] <= 'Z')
        w[i] += 32;
  }
}

static inline int is_word_char(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || (c == '\'') || (c >= 128);
}
int correct_stdin(DeletesMap d) {
  char buf[256];
  int ch = fgetc(stdin);
  while (ch != EOF) {
    if (is_word_char(ch)) {
      int len = 0;
      while (ch != EOF && is_word_char(ch) && len < 255) {
        buf[len++] = ch;
        ch = fgetc(stdin);
      }
      buf[len] = '\0';
      WordCase c = detect_case(buf);
      uint8_t dist;
      uint64_t idx = guess_word_from_deletes(d, buf, &dist);
      if (idx < d.words.length) {
        char *s = strdup(&d.words.words[d.words.indices[idx]]);
        apply_case(s, c);
        printf("%s", s);
        free(s);
      } else
        printf("%s", buf);
    } else {
      putchar(ch);
      ch = fgetc(stdin);
    }
  }
  return 0;
}

int main(int argc, const char **argv) {
  DeletesMap m;
  atexit((void (*)(void))gr);
  if (argc == 2) {
    if (load_file(&m, argv[1], N_WORDS, N_DELETES) >= 0)
      return correct_stdin(m);
  } else
    puts("Usage: respell <wordlist>");
  return 0;
}
