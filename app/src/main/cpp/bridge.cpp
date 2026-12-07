#include <jni.h>
#include <whisper.h>
#include <vector>
#include <string>
#include <thread>
#include <mutex>
#include <algorithm>
#include <cmath>
#include <chrono>
#include <android/log.h>
#ifdef CLIPPER_VULKAN
#include <vulkan/vulkan.h>
#endif
static bool gpu_available(){
#ifdef CLIPPER_VULKAN
 VkApplicationInfo app{}; app.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO; app.apiVersion=VK_API_VERSION_1_1;
 VkInstanceCreateInfo info{}; info.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO; info.pApplicationInfo=&app; VkInstance instance=VK_NULL_HANDLE;
 if(vkCreateInstance(&info,nullptr,&instance)!=VK_SUCCESS)return false;
 uint32_t count=0; auto rc=vkEnumeratePhysicalDevices(instance,&count,nullptr); vkDestroyInstance(instance,nullptr); return rc==VK_SUCCESS && count>0;
#else
 return false;
#endif
}
static bool cached_gpu=false;
struct Observer { JavaVM* vm; jobject obj; jmethodID progress; jmethodID cancel; jmethodID diagnostic; int64_t duration_ms; std::chrono::steady_clock::time_point deadline; };
static std::mutex model_mutex;
static whisper_context* cached=nullptr;
static std::string cached_path;
extern "C" JNIEXPORT jobjectArray JNICALL Java_com_takahide26_clipper_MainActivity_nativeCaption(JNIEnv* env,jclass,jstring model,jbyteArray pcm,jstring language,jint quality,jobject observer){
jclass dc=env->GetObjectClass(observer);jmethodID dm=env->GetMethodID(dc,"diagnostic","(Ljava/lang/String;)V");env->DeleteLocalRef(dc);auto diag=[&](const std::string& s){jstring j=env->NewStringUTF(s.c_str());env->CallVoidMethod(observer,dm,j);env->DeleteLocalRef(j);};diag("Native entry; automatic backend; waiting for model lock");
const char* path=env->GetStringUTFChars(model,nullptr);auto cp=whisper_context_default_params();cp.use_gpu=gpu_available();std::lock_guard<std::mutex> guard(model_mutex);diag("Model lock acquired");if(!cached||cached_path!=path){diag(cp.use_gpu?"Requesting Vulkan backend":"CPU backend selected");if(cached)whisper_free(cached);cached=whisper_init_from_file_with_params(path,cp);if(!cached && cp.use_gpu){diag("GPU initialization failed; retry CPU");cp.use_gpu=false;cached=whisper_init_from_file_with_params(path,cp);}cached_gpu=cp.use_gpu;cached_path=path;}diag(cached_gpu?"GPU requested; actual placement determined by Whisper":"CPU requested");auto* ctx=cached;env->ReleaseStringUTFChars(model,path);if(!ctx){diag("Model load failed");return nullptr;}diag("Model ready");
jsize n=env->GetArrayLength(pcm);std::vector<jbyte> bytes(n);env->GetByteArrayRegion(pcm,0,n,bytes.data());std::vector<float> samples(n/2);for(int i=0;i<n/2;i++){unsigned v=(unsigned char)bytes[2*i]|((unsigned)(unsigned char)bytes[2*i+1]<<8);samples[i]=(v>=32768?int(v)-65536:int(v))/32768.f;}
const char* lang=env->GetStringUTFChars(language,nullptr);auto p=whisper_full_default_params(quality!=2?WHISPER_SAMPLING_GREEDY:WHISPER_SAMPLING_BEAM_SEARCH);p.language=lang;p.n_threads=std::max(1u,std::min(6u,std::thread::hardware_concurrency()));p.greedy.best_of=1;p.beam_search.beam_size=quality==2?2:1;p.token_timestamps=quality!=0; p.temperature_inc=0.0f;
 jclass oc=env->GetObjectClass(observer);JavaVM* vm=nullptr;env->GetJavaVM(&vm);Observer o{vm,env->NewGlobalRef(observer),env->GetMethodID(oc,"progress","(I)V"),env->GetMethodID(oc,"cancelled","()Z"),dm,static_cast<int64_t>(samples.size()/16),std::chrono::steady_clock::now()+std::chrono::seconds(quality==2?120:60)};env->DeleteLocalRef(oc);
 p.progress_callback=[](whisper_context*,whisper_state*,int progress,void* data){auto* o=static_cast<Observer*>(data);JNIEnv* e=nullptr;bool attach=o->vm->GetEnv((void**)&e,JNI_VERSION_1_6)!=JNI_OK;if(attach&&o->vm->AttachCurrentThread(&e,nullptr)!=JNI_OK)return;e->CallVoidMethod(o->obj,o->progress,(jint)progress);if(attach)o->vm->DetachCurrentThread();};p.progress_callback_user_data=&o;
 p.new_segment_callback=[](whisper_context* ctx,whisper_state*,int,void* data){auto* o=static_cast<Observer*>(data);int n=whisper_full_n_segments(ctx);if(n<=0||o->duration_ms<=0)return;int pct=static_cast<int>(std::min<int64_t>(99,whisper_full_get_segment_t1(ctx,n-1)*1000/o->duration_ms));JNIEnv* e=nullptr;bool attach=o->vm->GetEnv((void**)&e,JNI_VERSION_1_6)!=JNI_OK;if(attach&&o->vm->AttachCurrentThread(&e,nullptr)!=JNI_OK)return;e->CallVoidMethod(o->obj,o->progress,(jint)pct);if(attach)o->vm->DetachCurrentThread();};p.new_segment_callback_user_data=&o;
 p.abort_callback=[](void* data)->bool{auto* o=static_cast<Observer*>(data);if(std::chrono::steady_clock::now()>o->deadline)return true;JNIEnv* e=nullptr;bool attach=o->vm->GetEnv((void**)&e,JNI_VERSION_1_6)!=JNI_OK;if(attach&&o->vm->AttachCurrentThread(&e,nullptr)!=JNI_OK)return true;bool stop=e->CallBooleanMethod(o->obj,o->cancel)==JNI_TRUE;if(attach)o->vm->DetachCurrentThread();return stop;};p.abort_callback_user_data=&o;
 // Whisper audio context is measured in 20 ms encoder frames. Short clips
 // need not encode a full 30-second window. Keep a 2-second margin.
 if(samples.size()<28*16000){
   int frames=static_cast<int>((samples.size()+319)/320)+100;
   p.audio_ctx=std::min(1500,std::max(256,((frames+63)/64)*64));
 }
 if(quality==0){p.max_len=0;p.split_on_word=false;}
 p.no_context=true;p.no_speech_thold=0.6f;if(quality!=0){p.max_len=48;p.split_on_word=true;}p.translate=false;p.print_progress=false;p.print_realtime=false;p.print_timestamps=false;double energy=0;for(float x:samples)energy+=x*x;double rms=samples.empty()?0:std::sqrt(energy/samples.size());
 __android_log_print(ANDROID_LOG_INFO,"ClipperCaption","PCM seconds=%.2f RMS=%.5f threads=%d quality=%d context=%d",samples.size()/16000.0,rms,p.n_threads,quality,p.audio_ctx);
 diag("PCM RMS="+std::to_string(rms)+" threads="+std::to_string(p.n_threads)+" audio_ctx="+std::to_string(p.audio_ctx));int rc=0;if(rms<0.0001){env->ReleaseStringUTFChars(language,lang);env->DeleteGlobalRef(o.obj);return env->NewObjectArray(0,env->FindClass("java/lang/String"),nullptr);}
 p.encoder_begin_callback=[](whisper_context*,whisper_state*,void* data)->bool{auto* ob=static_cast<Observer*>(data);JNIEnv* e=nullptr;bool attach=ob->vm->GetEnv((void**)&e,JNI_VERSION_1_6)!=JNI_OK;if(!attach||ob->vm->AttachCurrentThread(&e,nullptr)==JNI_OK){jstring msg=e->NewStringUTF("Encoder begin callback");e->CallVoidMethod(ob->obj,ob->diagnostic,msg);e->DeleteLocalRef(msg);if(attach)ob->vm->DetachCurrentThread();}return std::chrono::steady_clock::now()<static_cast<Observer*>(data)->deadline;};p.encoder_begin_callback_user_data=&o;
 diag("whisper_full start; reduced context");rc=whisper_full(ctx,p,samples.data(),samples.size());diag("whisper_full returned rc="+std::to_string(rc));
 if(rc && cached_gpu && std::chrono::steady_clock::now()<o.deadline && !p.abort_callback(p.abort_callback_user_data)){
 diag("GPU-requested inference failed; retry CPU");whisper_free(cached);cached=nullptr;cp.use_gpu=false;cached_gpu=false;cached=whisper_init_from_file_with_params(cached_path.c_str(),cp);ctx=cached;if(ctx){rc=whisper_full(ctx,p,samples.data(),samples.size());diag("CPU retry rc="+std::to_string(rc));}
 }
 if(false && rc && p.audio_ctx>0 && !p.abort_callback(p.abort_callback_user_data)){
   diag("Retry with full context");p.audio_ctx=0;rc=whisper_full(ctx,p,samples.data(),samples.size());diag("Retry rc="+std::to_string(rc));
 }env->ReleaseStringUTFChars(language,lang);env->DeleteGlobalRef(o.obj);if(rc){__android_log_print(ANDROID_LOG_ERROR,"ClipperCaption","Inference failed rc=%d",rc);if(std::chrono::steady_clock::now()>o.deadline){env->ThrowNew(env->FindClass("java/io/IOException"),"Inference timeout in audio chunk; inspect Settings diagnostics");}return nullptr;}int count=whisper_full_n_segments(ctx);__android_log_print(ANDROID_LOG_INFO,"ClipperCaption","Inference complete segments=%d",count);whisper_print_timings(ctx);jclass cls=env->FindClass("java/lang/String");auto result=env->NewObjectArray(count*3,cls,nullptr);for(int i=0;i<count;i++){std::string vals[]={std::to_string(whisper_full_get_segment_t0(ctx,i)*10),std::to_string(whisper_full_get_segment_t1(ctx,i)*10),whisper_full_get_segment_text(ctx,i)};for(int j=0;j<3;j++){jstring value=env->NewStringUTF(vals[j].c_str());env->SetObjectArrayElement(result,i*3+j,value);env->DeleteLocalRef(value);}}return result;}
