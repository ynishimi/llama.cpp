#include "llama.h"
#include <algorithm>
#include <clocale>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/stat.h>
#include <vector>

extern "C" {
#include "provider.h"
}

static ax_loop_t rt;

struct my_user_data {
    struct cache    c;
    struct provider p;
    uint64_t        size = 0;
};


static bool provider_read(provider * p, unsigned char * dst, uint64_t offset, size_t len) {
    provider_req reqs[PENDING_MAX];
    for (auto & r : reqs) {
        r.state = REQ_DONE;
    }

    bool failed = false;
    while (true) {
        for (auto & r : reqs) {
            if (r.state == REQ_ERROR) {
                failed = true;
            }
            const bool free = r.state == REQ_DONE || r.state == REQ_ERROR;
            if (!free || failed || len == 0) {
                continue;
            }

            // register new req
            const int    block_id = offset / SLOT_SIZE;
            const size_t off      = offset % SLOT_SIZE;
            r = {
                .block_id = block_id,
                .off      = off,
                .len      = std::min<size_t>(SLOT_SIZE - off, len),
                .dst      = dst,
                .state    = REQ_NEW,
                .slot     = -1,
            };
            if (provider_register_req(p, &r) != 0) {
                r.state = REQ_ERROR;
                failed  = true;
                continue;
            }
            offset += r.len;
            dst    += r.len;
            len    -= r.len;
        }

        if (p->n_pending == 0 && (failed || len == 0)) {
            break;
        }
        provider_start(p);
        if (p->n_pending > 0) {
            ax_run(&rt);
        }
    }
    return !failed;
}

static size_t my_read_callback(void * userdata, void * dst, uint64_t offset, size_t len) {
    auto * src = (my_user_data *) userdata;
    if (offset + len > src->size) {
        return 0;
    }
    return provider_read(&src->p, (unsigned char *) dst, offset, len) ? len : 0;
}

// fill the batch with tokens at consecutive positions starting from pos_0, output logits only for the last one
static void batch_set_tokens(llama_batch_ext * batch, const llama_token * tokens, int32_t n_tokens, llama_pos pos_0) {
    llama_batch_ext_clear(batch);
    for (int32_t i = 0; i < n_tokens; ++i) {
        const int32_t idx = llama_batch_ext_add_token(batch, 0, tokens[i]);
        const llama_pos pos = pos_0 + i;
        llama_batch_ext_set_pos(batch, idx, &pos);
    }
    llama_batch_ext_set_output_logits(batch, n_tokens - 1, true);
}

static void print_usage(int, char ** argv) {
    printf("\nexample usage:\n");
    printf("\n    %s -m model.gguf [-n n_predict] [-ngl n_gpu_layers] [--pause] [prompt]\n", argv[0]);
    printf("\n    --pause  wait for return between the two loads \n");  // todo: test
    printf("\n");
}

int main(int argc, char ** argv) {
    std::setlocale(LC_NUMERIC, "C");

    // path to the model gguf file
    std::string model_path;
    // prompt to generate text from
    std::string prompt = "Hello my name is";
    // number of layers to offload to the GPU
    int ngl = 99;
    // number of tokens to predict
    int n_predict = 32;
    // wait for return between the first and the second load
    // todo: test
    bool        pause     = false;

    // parse command line arguments

    {
        int i = 1;
        for (; i < argc; i++) {
            if (strcmp(argv[i], "-m") == 0) {
                if (i + 1 < argc) {
                    model_path = argv[++i];
                } else {
                    print_usage(argc, argv);
                    return 1;
                }
            } else if (strcmp(argv[i], "-n") == 0) {
                if (i + 1 < argc) {
                    try {
                        n_predict = std::stoi(argv[++i]);
                    } catch (...) {
                        print_usage(argc, argv);
                        return 1;
                    }
                } else {
                    print_usage(argc, argv);
                    return 1;
                }
            } else if (strcmp(argv[i], "-ngl") == 0) {
                if (i + 1 < argc) {
                    try {
                        ngl = std::stoi(argv[++i]);
                    } catch (...) {
                        print_usage(argc, argv);
                        return 1;
                    }
                } else {
                    print_usage(argc, argv);
                    return 1;
                }
                // todo: test
            } else if (strcmp(argv[i], "--pause") == 0) {
                pause = true;
            } else {
                // prompt starts here
                break;
            }
        }
        if (model_path.empty()) {
            print_usage(argc, argv);
            return 1;
        }
        if (i < argc) {
            prompt = argv[i++];
            for (; i < argc; i++) {
                prompt += " ";
                prompt += argv[i];
            }
        }
    }

    llama_backend_init();

    // initialize the model

    llama_model_params model_params = llama_model_default_params();
    model_params.n_gpu_layers = ngl;

    llama_model * model = nullptr;
    {
        my_user_data src;
        struct stat st;
        if (stat(model_path.c_str(), &st) != 0) {
            fprintf(stderr, "%s: error: unable to stat %s\n", __func__, model_path.c_str());
            return 1;
        }
        src.size = (uint64_t) st.st_size;

        const int n_slots = (src.size + SLOT_SIZE - 1) / SLOT_SIZE;
        if (cache_init(&src.c, n_slots) != 0) {
            fprintf(stderr, "%s: error: unable to init cache\n", __func__);
            return 1;
        }
        if (provider_init(&src.p, &src.c) != 0) {
            fprintf(stderr, "%s: error: unable to init provider\n", __func__);
            cache_destroy(&src.c);
            return 1;
        }

        // ax
        if (ax_init(&rt) != 0) {
            return 1;
        }
        static const struct tcp_axsock_ops ops = {
            .on_connect = on_connect,
            .on_read    = on_read,
            .on_write   = on_write,
        };
        struct tcp_axsock_cb cb = { .ptr = &src.p, .ops = &ops };
        if (tcp_init_axsock(&src.p.sk, &rt, &cb) != 0) {
            return -1;
        }

        struct socket_addr addr;
        socket_addr_set(&addr, 127, 0, 0, 1, PORT);
        tcp_axconnect_ip4(&src.p.sk, &addr);

        // the first attempt should be slow, the second attempt should be faster thanks to the cache
        for (int i = 0; i < 2; i++) {
            if (model != nullptr) {
                llama_model_free(model);
            }
            // todo: test
            if (i > 0 && pause) {
                fprintf(stderr, "%s: press return to start load %d\n", __func__, i + 1);
                getchar();
            }
            const long hit0  = src.c.n_hit;
            const long miss0 = src.c.n_miss;
            const int64_t t0 = ggml_time_us();

            model = llama_model_load_from_reader(my_read_callback, &src, src.size, model_params);

            const int64_t t1 = ggml_time_us();
            fprintf(stderr, "%s: load %d: %.3f s, hit=%ld miss=%ld\n", __func__, i + 1,
                    (t1 - t0) / 1e6, src.c.n_hit - hit0, src.c.n_miss - miss0);
            if (model == nullptr) {
                break;
            }
        }

    provider_destroy(&src.p);
    cache_destroy(&src.c);

    tcp_deinit_axsock(&src.p.sk);
    ax_deinit(&rt);
    }

    if (model == NULL) {
        fprintf(stderr , "%s: error: unable to load model\n" , __func__);
        return 1;
    }

    const llama_vocab * vocab = llama_model_get_vocab(model);
    // tokenize the prompt

    // find the number of tokens in the prompt
    const int n_prompt = -llama_tokenize(vocab, prompt.c_str(), prompt.size(), NULL, 0, true, true);

    // allocate space for the tokens and tokenize the prompt
    std::vector<llama_token> prompt_tokens(n_prompt);
    if (llama_tokenize(vocab, prompt.c_str(), prompt.size(), prompt_tokens.data(), prompt_tokens.size(), true, true) < 0) {
        fprintf(stderr, "%s: error: failed to tokenize the prompt\n", __func__);
        return 1;
    }

    // initialize the context

    llama_context_params ctx_params = llama_context_default_params();
    // n_ctx is the context size
    ctx_params.n_ctx = n_prompt + n_predict - 1;
    // n_batch is the maximum number of tokens that can be processed in a single call to llama_decode
    ctx_params.n_batch = n_prompt;
    // enable performance counters
    ctx_params.no_perf = false;

    llama_context * ctx = llama_init_from_model(model, ctx_params);

    if (ctx == NULL) {
        fprintf(stderr , "%s: error: failed to create the llama_context\n" , __func__);
        return 1;
    }

    // initialize the sampler

    auto sparams = llama_sampler_chain_default_params();
    sparams.no_perf = false;
    llama_sampler * smpl = llama_sampler_chain_init(sparams);

    llama_sampler_chain_add(smpl, llama_sampler_init_greedy());

    // print the prompt token-by-token

    for (auto id : prompt_tokens) {
        char buf[128];
        int n = llama_token_to_piece(vocab, id, buf, sizeof(buf), 0, true);
        if (n < 0) {
            fprintf(stderr, "%s: error: failed to convert token to piece\n", __func__);
            return 1;
        }
        std::string s(buf, n);
        printf("%s", s.c_str());
    }

    // prepare a batch for the prompt

    llama_batch_ext * batch = llama_batch_ext_init(ctx);
    int n_tokens = n_prompt; // number of tokens in the current batch

    batch_set_tokens(batch, prompt_tokens.data(), n_prompt, 0);

    if (llama_model_has_encoder(model)) {
        if (llama_process(ctx, LLAMA_PROCESS_TYPE_ENCODE, batch)) {
            fprintf(stderr, "%s : failed to eval\n", __func__);
            return 1;
        }

        llama_token decoder_start_token_id = llama_model_decoder_start_token(model);
        if (decoder_start_token_id == LLAMA_TOKEN_NULL) {
            decoder_start_token_id = llama_vocab_bos(vocab);
        }

        batch_set_tokens(batch, &decoder_start_token_id, 1, 0);
        n_tokens = 1;
    }

    // main loop

    const auto t_main_start = ggml_time_us();
    int n_decode = 0;
    llama_token new_token_id;

    for (int n_pos = 0; n_pos + n_tokens < n_prompt + n_predict; ) {
        // evaluate the current batch with the transformer model
        if (llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch)) {
            fprintf(stderr, "%s : failed to eval, return code %d\n", __func__, 1);
            return 1;
        }

        n_pos += n_tokens;

        // sample the next token
        {
            new_token_id = llama_sampler_sample(smpl, ctx, -1);

            // is it an end of generation?
            if (llama_vocab_is_eog(vocab, new_token_id)) {
                break;
            }

            char buf[128];
            int n = llama_token_to_piece(vocab, new_token_id, buf, sizeof(buf), 0, true);
            if (n < 0) {
                fprintf(stderr, "%s: error: failed to convert token to piece\n", __func__);
                return 1;
            }
            std::string s(buf, n);
            printf("%s", s.c_str());
            fflush(stdout);

            // prepare the next batch with the sampled token
            batch_set_tokens(batch, &new_token_id, 1, n_pos);
            n_tokens = 1;

            n_decode += 1;
        }
    }

    printf("\n");

    const auto t_main_end = ggml_time_us();

    fprintf(stderr, "%s: decoded %d tokens in %.2f s, speed: %.2f t/s\n",
            __func__, n_decode, (t_main_end - t_main_start) / 1000000.0f, n_decode / ((t_main_end - t_main_start) / 1000000.0f));

    fprintf(stderr, "\n");
    llama_perf_sampler_print(smpl);
    llama_perf_context_print(ctx);
    fprintf(stderr, "\n");

    llama_batch_ext_free(batch);
    llama_sampler_free(smpl);
    llama_free(ctx);
    llama_model_free(model);

    return 0;
}
