#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(char) == 1, "Bugs are comming ");

// garbage register
int gr(void *ptr) {
  // actually more an arena
  static void **gr_reg = NULL;
  static size_t gr_len = 0;
  if (ptr) {
    if (gr_reg) {
      void **new_gr = realloc(gr_reg, (gr_len + 1) * sizeof(*gr_reg));
      if (new_gr)
        gr_reg = new_gr;
      else
        return -1;
    } else
      gr_reg = malloc(sizeof(*gr_reg));
    gr_reg[gr_len] = ptr;
    gr_len++;
    return 1;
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
  uint64_t length;
  char *words;
  uint64_t data_size;
  uint64_t *indices;
} WordList;
typedef struct {
  WordList words;
  int cache_distance;
  uint64_t dict_size;
  uint64_t *dict;
  uint64_t *map;
} DeletesMap;

WordList load_words(const char *path, size_t n_words) {
  FILE *f = fopen(path, "r");
  if (!f) {
    perror("Make sure the dictionary's there");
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
  indices[n_words] = 0;
  return (WordList){
      .length = word_index,
      .words = start,
      .data_size = file_size + 1,
      indices,
  };
}

uint64_t hash_string(const char *str, const int *skip) {
  uint64_t hash = 0xcbf29ce484222325ULL;
  uint64_t prime = 0x100000001b3ULL;

  for (unsigned idx = 0; str[idx]; idx++) {
    if (skip) {
      int do_skip = 0;
      for (int sk = 0; skip[sk] != -1; sk++)
        if (skip[sk] == idx) {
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
  if (r < 0 || r > n)
    return 0;
  else if (r == 0 || r == n)
    return 1;
  else if (r > n / 2)
    r = n - r; // Symmetry optimization

  uint64_t res = 1;
  for (uint64_t i = 1; i <= r; i++) {
    res *= n - i + 1;
    res /= i;
  }
  return res;
}

const uint64_t deletes_magic = 0xcbf29ce484222325ULL;
struct deletes_header {
  uint64_t magic;
  // the size of the data in bytes
  uint64_t size_words, size_indices, size_map, size_dict;
  uint64_t n_words;
  int cache_distance;
};

int dump_deletes(DeletesMap d, const char *path) {
  struct deletes_header header = {.magic = deletes_magic,
                                  .size_words = d.words.data_size,
                                  .size_indices =
                                      d.words.length * sizeof(*d.words.indices),
                                  .size_map = d.words.length * sizeof(*d.map),
                                  .size_dict = d.dict_size * sizeof(*d.dict),
                                  .n_words = d.words.length,
                                  .cache_distance = d.cache_distance};
  FILE *f = fopen(path, "wb");
  fwrite(&header, 1, sizeof(header), f);
  {
    fwrite(d.words.words, 1, header.size_words, f);
    fwrite(d.words.indices, 1, header.size_indices, f);
    fwrite(d.map, 1, header.size_map, f);
    fwrite(d.dict, 1, header.size_dict, f);
  }
  fclose(f);
  return 0;
}

int load_deletes(DeletesMap *d, const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return -2;

  struct deletes_header header;
  if (fread(&header, sizeof(header), 1, f) != 1) {
    fclose(f);
    return -11;
  }
  if (header.magic != deletes_magic) {
    fclose(f);
    return -10;
  }

  d->cache_distance = header.cache_distance;
  d->words.length = header.n_words;
  d->dict_size = header.size_dict / sizeof(uint64_t);

  // Allocate SEPARATELY to ensure alignment
  d->words.words = malloc(header.size_words);
  assert(gr(d->words.words));
  fread(d->words.words, 1, header.size_words, f);

  d->words.indices = malloc(header.size_indices);
  assert(gr(d->words.indices));
  fread(d->words.indices, 1, header.size_indices, f);

  d->map = malloc(header.size_map);
  assert(gr(d->map));
  fread(d->map, 1, header.size_map, f);

  d->dict = malloc(header.size_dict);
  assert(gr(d->dict));
  fread(d->dict, 1, header.size_dict, f);

  fclose(f);
  return 0;
}

int count_deletes(char *str, int cache_distance) {
  int len = strlen(str);
  int sum = 0;
  for (size_t i = 0; i <= cache_distance; i++)
    sum += comb(len, i);
  return sum;
}

int find_deletes(uint64_t *dict, char *word, int cache_distance) {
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
  return dict_idx; // FIX: removed the +1 to prevent memory gaps
}

DeletesMap create_deletes(WordList words, int cache_distance) {
  uint64_t dict_elements = 0;
  size_t n_words = words.length;

  for (size_t i = 0; i < n_words; i++)
    dict_elements +=
        count_deletes(&words.words[words.indices[i]], cache_distance);

  uint64_t *dict = calloc(dict_elements + 1, sizeof(uint64_t));
  assert(gr(dict));
  uint64_t *dict_ptr = dict;
  uint64_t *map = calloc(n_words + 1, sizeof(uint64_t));
  assert(gr(map));

  for (size_t i = 0; i < n_words; i++) {
    char *word = &words.words[words.indices[i]];
    map[i] = dict_ptr - dict;
    dict_ptr += find_deletes(dict_ptr, word, cache_distance);
  }

  // FIX: map terminator properly configured using pointer difference
  map[n_words] = dict_ptr - dict;

  return (DeletesMap){.words = words,
                      .dict = dict,
                      .dict_size = dict_elements + 1,
                      .map = map,
                      .cache_distance = cache_distance};
}

uint64_t guess_word_from_deletes(DeletesMap d, char *word, uint8_t *distance) {
  int word_len = strlen(word);
  uint64_t n_input_deletes = count_deletes(word, d.cache_distance);
  uint64_t *input_deletes = calloc(n_input_deletes, sizeof(uint64_t));
  find_deletes(input_deletes, word, d.cache_distance);

  uint64_t found = d.words.length;
  int found_distance = d.cache_distance + 1;

  int input_distance = 0;
  int input_next_del_dis = comb(word_len, input_distance);

  for (size_t k = 0; k < n_input_deletes; k++) {
    // FIX: Using >= to trigger distance boundary properly
    if (k >= input_next_del_dis) {
      input_distance++;
      input_next_del_dis += comb(word_len, input_distance);
    }
    uint64_t hash = input_deletes[k];
    for (size_t i = 0; i < d.words.length; i++) {
      int len = strlen(&d.words.words[d.words.indices[i]]);
      int n_deletes = 0;
      int next_dict_del_dis = comb(len, n_deletes);
      uint64_t start = d.map[i];
      uint64_t end = d.map[i + 1];
      for (uint64_t j = start; j < end; j++) {
        if (j - start >= next_dict_del_dis) {
          n_deletes++;
          next_dict_del_dis += comb(len, n_deletes);
        }
        if (d.dict[j] == hash && n_deletes + input_distance < found_distance) {
          found = i;
          found_distance = n_deletes + input_distance;
          if (found_distance == 0) {
            if (distance)
              *distance = found_distance;
            return found;
          }
        }
      }
    }
  }

  // FIX: Freeing to prevent memory leak
  free(input_deletes);

  if (distance)
    *distance = found_distance;

  return found;
}

int load_file(DeletesMap *d, const char *wordlist, size_t n_words,
              int cache_distance) {
  int ret;
  char bin_path[202] = {0};
  snprintf(bin_path, sizeof(bin_path), "%s.bin", wordlist);
  assert(bin_path[sizeof(bin_path) - 2] == '\0'); // overflow or maybe not!!

  ret = load_deletes(d, bin_path);
  if (ret < 0 || d->words.length != n_words ||
      d->cache_distance != cache_distance) {
    WordList words = load_words(wordlist, n_words);

    *d = create_deletes(words, cache_distance);
    return dump_deletes(*d, bin_path);
  } else
    return 0;
}

void clear_gr() { assert(!gr(NULL)); }

static inline int is_word(unsigned char c) {
  return ('a' <= c && c <= 'z') || ('A' <= c && c <= 'Z') ||
         ('1' <= c && c <= '0');
}
static inline int is_subword_sep(unsigned char c) {
  return c == '-' || c == '\'';
}
int correct_stdin(DeletesMap d) {
  char buffer[200] = {0};
  int8_t buffer_len = 0;
  char sub_word[200];
  uint8_t sub_word_len = 0;
  uint8_t distances[5][2] = {0};

  char ch = fgetc(stdin);

  for (;;) {
    while (is_word(ch) ||
           is_subword_sep(ch) && strlen(buffer) < sizeof(buffer) - 1) {
      buffer[buffer_len++] = ch;

      ch = fgetc(stdin);
    }

    char *buffer_head = buffer;
    while (buffer_head[0] !=
           '\0') { // we pass through all sub words and strip them
      memset(sub_word, 0, sizeof(sub_word));
      sub_word_len = 0;

      uint8_t best_len = strlen(buffer_head);
      uint8_t best_distance = strlen(buffer_head);
      uint64_t best_word = d.words.length;
      for (size_t len = 0; len <= strlen(buffer_head); len++) {
        if (is_subword_sep(buffer_head[len]) || len >= strlen(buffer_head)) {
          // we just passed a possible word!!!
          uint8_t this_distance = sub_word_len;
          uint64_t this_guess =
              guess_word_from_deletes(d, sub_word, &this_distance);
          if (this_guess < d.words.length && this_distance <= best_distance) {
            best_len = len;
            best_distance = this_distance;
            best_word = this_guess;
            // you may skip if the guess is a perfect match
          }
        }
        sub_word[sub_word_len++] = buffer_head[ch];
      }
      buffer_head += best_len;
      printf("%s", &d.words.words[d.words.indices[best_word]]);
    }
    buffer_len = 0;
    memset(buffer, 0, sizeof(buffer));

    if (ch == EOF) {
      break;
    } else {
      printf("%c", ch);
    }
    ch = fgetc(stdin);

    fflush(stdout);
  }
  return 0;
}

int main(int argc, const char **argv) {
  DeletesMap m;
  atexit(clear_gr);
  if (argc == 2) {
    int ret = load_file(&m, argv[1], 100000, 2);
    if (ret >= 0)
      return correct_stdin(m);
    else
      printf("Error loading data: %d", ret);
  } else {
    puts("respell, Spelling corrector usage:\n"
         "pipe to: respell </path/to/wordlist.txt>\n"
         "  echo Hello world | respell /usr/share/respell/en.txt\n");
  }

  return 0;
}
