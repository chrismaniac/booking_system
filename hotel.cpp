#include "splashkit.h"
#include <algorithm>
#include <cctype>
#include <vector>
#include <cstdlib>

#define USE_APIS
#define USE_SQLITE

#ifdef USE_SQLITE
  #include <sqlite3.h>
#endif

#ifdef USE_APIS
  #include <curl/curl.h>
  #include "nlohmann/json.hpp"   // use quotes; MSYS2 installs to /mingw64/include
  using njson = nlohmann::json;  // avoid SplashKit's 'json' name
#endif

// ---------------- Data model ----------------
struct Extras { bool breakfast=false; bool parking=false; };

struct Room {
    string type;
    double price_per_night;
    bool   is_booked=false;
    string guest_name;
    int    nights=0;
    Extras extras{};
    bool   discount_applied=false;
    string city_for_weather;
    int    id_in_db=-1;
};

const double BREAKFAST_FEE = 15.0;
const double PARKING_FEE   = 10.0;
const int    DISCOUNT_NIGHTS = 5;
const double DISCOUNT_RATE   = 0.10;

// ---------------- Small utils ----------------
string lower_copy(string s){
    transform(s.begin(), s.end(), s.begin(),
              [](unsigned char c){ return (char)tolower(c); });
    return s;
}

int get_int(const string &prompt){
    while(true){
        write(prompt + ": ");
        string s = read_line();
        if(is_integer(s)) return convert_to_integer(s);
        write_line("Please enter a whole number.");
    }
}

bool get_yes_no(const string &prompt){
    while(true){
        write(prompt + " (y/n): ");
        string s = lower_copy(read_line());
        if(s=="y"||s=="yes") return true;
        if(s=="n"||s=="no") return false;
        write_line("Please answer y or n.");
    }
}

double calc_total(const Room& r){
    double base = r.nights * r.price_per_night;
    if(r.discount_applied) base *= (1.0 - DISCOUNT_RATE);
    double add = (r.extras.breakfast?BREAKFAST_FEE:0) + (r.extras.parking?PARKING_FEE:0);
    return base + add;
}

// ---------------- SQLite (persistence) ----------------
#ifdef USE_SQLITE
sqlite3* g_db = nullptr;

bool db_exec(const string& sql){
    char* err=nullptr;
    int rc = sqlite3_exec(g_db, sql.c_str(), nullptr, nullptr, &err);
    if(rc!=SQLITE_OK){
        if(err){ write_line(string("SQL error: ")+err); sqlite3_free(err); }
        return false;
    }
    return true;
}

bool db_open(){
    if(sqlite3_open("hotel.db",&g_db)){
        write_line(string("DB open failed: ")+sqlite3_errmsg(g_db));
        return false;
    }
    db_exec("PRAGMA journal_mode=WAL;");
    return db_exec(
        "CREATE TABLE IF NOT EXISTS bookings ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "room_index INT, room_type TEXT, price REAL,"
        "guest TEXT, nights INT, breakfast INT, parking INT, discount INT,"
        "city TEXT, total REAL, created_at TEXT DEFAULT CURRENT_TIMESTAMP);");
}

int db_insert_booking(int room_index, const Room& r){
    sqlite3_stmt* st=nullptr;
    const char* INS =
      "INSERT INTO bookings (room_index,room_type,price,guest,nights,"
      "breakfast,parking,discount,city,total) VALUES (?,?,?,?,?,?,?,?,?,?);";
    if(sqlite3_prepare_v2(g_db,INS,-1,&st,nullptr)!=SQLITE_OK) return -1;

    sqlite3_bind_int   (st,1,room_index);
    sqlite3_bind_text  (st,2,r.type.c_str(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_double(st,3,r.price_per_night);
    sqlite3_bind_text  (st,4,r.guest_name.c_str(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_int   (st,5,r.nights);
    sqlite3_bind_int   (st,6,r.extras.breakfast?1:0);
    sqlite3_bind_int   (st,7,r.extras.parking?1:0);
    sqlite3_bind_int   (st,8,r.discount_applied?1:0);
    sqlite3_bind_text  (st,9,r.city_for_weather.c_str(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_double(st,10,calc_total(r));

    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc==SQLITE_DONE ? (int)sqlite3_last_insert_rowid(g_db) : -1;
}

bool db_delete_booking(int id){
    sqlite3_stmt* st=nullptr; const char* DEL="DELETE FROM bookings WHERE id=?;";
    if(sqlite3_prepare_v2(g_db,DEL,-1,&st,nullptr)!=SQLITE_OK) return false;
    sqlite3_bind_int(st,1,id);
    int rc = sqlite3_step(st); sqlite3_finalize(st);
    return rc==SQLITE_DONE;
}

void db_load_into_rooms(Room rooms[], int n){
    // clear in-memory state
    for(int i=0;i<n;++i){
        rooms[i].is_booked=false; rooms[i].guest_name=""; rooms[i].nights=0;
        rooms[i].extras=Extras{}; rooms[i].discount_applied=false;
        rooms[i].city_for_weather.clear(); rooms[i].id_in_db=-1;
    }

    const char* SEL="SELECT id,room_index,guest,nights,breakfast,parking,discount,city FROM bookings;";
    sqlite3_stmt* st=nullptr; if(sqlite3_prepare_v2(g_db,SEL,-1,&st,nullptr)!=SQLITE_OK) return;

    while(sqlite3_step(st)==SQLITE_ROW){
        int id  = sqlite3_column_int(st,0);
        int idx = sqlite3_column_int(st,1);
        if(idx<0||idx>=n) continue;
        Room &r=rooms[idx];
        r.is_booked=true;
        r.guest_name=(const char*)sqlite3_column_text(st,2);
        r.nights=sqlite3_column_int(st,3);
        r.extras.breakfast=sqlite3_column_int(st,4)!=0;
        r.extras.parking  =sqlite3_column_int(st,5)!=0;
        r.discount_applied=sqlite3_column_int(st,6)!=0;
        const unsigned char* c = sqlite3_column_text(st,7);
        r.city_for_weather = c? (const char*)c : "";
        r.id_in_db=id;
    }
    sqlite3_finalize(st);
}
#endif

// ---------------- APIs ----------------
#ifdef USE_APIS
#include <curl/curl.h>
#include "nlohmann/json.hpp"
using njson = nlohmann::json;

static size_t curl_write(void* c,size_t s,size_t n,void* u){
    ((std::string*)u)->append((char*)c, s*n);
    return s*n;
}

string env_or_empty(const char* name){
    const char* v = getenv(name);
    return v ? string(v) : string();
}

// Minimal URL-encode (space -> %20). Good enough for city names.
string url_encode_spaces(string s){
    for(char &ch : s) if(ch==' ') ch = '%', s.insert(&ch - &s[0] + 1, "20"), ch = 'X'; // temp mark
    // fix 'X' to '%' (we inserted extra characters; simpler: do a pass)
    string out; out.reserve(s.size());
    for(size_t i=0;i<s.size();++i){
        if(s[i]=='X'){ out.push_back('%'); } else out.push_back(s[i]); }
    return out;
}

// GET -> {ok, body, curl_code, curl_err}
struct HttpResp { bool ok; std::string body; long http; CURLcode code; std::string err; };

HttpResp http_get_raw(const string& url){
    CURL* curl = curl_easy_init();
    HttpResp r{false,"",0,CURLE_FAILED_INIT,"init failed"};
    if(!curl) return r;

    std::string buf, errbuf(CURL_ERROR_SIZE, '\0');
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, curl_write);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buf);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf.data());
    // helpful when debugging TLS on Windows:
    // curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    // curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

    CURLcode cc = curl_easy_perform(curl);
    long http_code = 0; curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    if(cc != CURLE_OK){
        return {false, buf, http_code, cc, errbuf};
    }
    return {http_code>=200 && http_code<300, buf, http_code, CURLE_OK, ""};
}

njson parse_json_safely(const std::string& s){
    try{ return njson::parse(s); } catch(...){ return njson{}; }
}

// ExchangeRate-API (AUD -> target)
double fx_rate_AUD_to(const string& target){
    string key = env_or_empty("EXCHANGERATE_API_KEY");
    if(key.empty()){ write_line("[FX] Missing EXCHANGERATE_API_KEY"); return 1.0; }

    string url = "https://v6.exchangerate-api.com/v6/" + key + "/pair/AUD/" + target;
    auto r = http_get_raw(url);
    if(!r.ok){
        write_line("[FX] HTTP fail code="+std::to_string(r.http)+" curl="+std::to_string((int)r.code)+" msg="+r.err);
        return 1.0;
    }
    njson j = parse_json_safely(r.body);
    if(!j.is_object()){
        write_line("[FX] JSON parse failed");
        return 1.0;
    }
    if(j.value("result","")=="success" && j.contains("conversion_rate")){
        return j["conversion_rate"].get<double>();
    }
    write_line("[FX] API said: " + j.dump().substr(0,200));
    return 1.0;
}

// WeatherAPI (current)
string weather_summary(const string& city_in){
    string key = env_or_empty("WEATHERAPI_KEY");
    if(key.empty()) return "Weather: missing WEATHERAPI_KEY";
    if(city_in.empty()) return "Weather: city not set";

    string city = url_encode_spaces(city_in);
    string url = "http://api.weatherapi.com/v1/current.json?key="+key+"&q="+city+"&aqi=no";

    auto r = http_get_raw(url);
    if(!r.ok){
        return "Weather HTTP error code="+std::to_string(r.http)+" curl="+std::to_string((int)r.code);
    }
    njson j = parse_json_safely(r.body);
    try{
        string cond = j["current"]["condition"]["text"].get<string>();
        double temp = j["current"]["temp_c"].get<double>();
        return "Weather in " + city_in + ": " + cond + ", " + std::to_string((int)temp) + " C";
    }catch(...){
        return "Weather parse failed: " + (j.is_object()? j.dump().substr(0,120) : string("invalid JSON"));
    }
}
#else
// no-API stubs
double fx_rate_AUD_to(const string&){ return 1.0; }
string weather_summary(const string&){ return "Weather: offline";}
#endif

// ---------------- Features ----------------
void show_menu(){
    write_line("\n===== Hotel Booking System =====");
    write_line("1. Book a room");
    write_line("2. Check availability");
    write_line("3. Show all bookings");
    write_line("4. Search + update nights (by guest)");
    write_line("5. Cancel a booking (by number)");
    write_line("6. Show stats");
    write_line("7. Reload from database");
    write_line("8. Exit");
}

void check_availability(Room rooms[], int n){
    write_line("\nRooms available:");
    bool any=false;
    for(int i=0;i<n;i++){
        if(!rooms[i].is_booked){
            write_line(std::to_string(i+1)+". "+rooms[i].type+
                       " - $"+std::to_string((int)rooms[i].price_per_night)+" per night");
            any=true;
        }
    }
    if(!any) write_line("No rooms available right now.");
}

void show_bookings(Room rooms[], int n){
    write_line("\nCurrent Bookings:");
    bool found=false;
    for(int i=0;i<n;i++){
        if(rooms[i].is_booked){
            const Room& r=rooms[i];
            write_line(std::to_string(i+1)+". "+r.guest_name+" | "+r.type+
                       " | nights: "+std::to_string(r.nights)+
                       (r.extras.breakfast?" | breakfast":"")+
                       (r.extras.parking?" | parking":"")+
                       (r.discount_applied?" | 10% off":"")+
                       " | total: $"+std::to_string((int)calc_total(r)));
            found=true;
        }
    }
    if(!found) write_line("No bookings yet.");
}

Room* find_booking_by_guest(Room rooms[], int n, const string& guest){
    string t=lower_copy(guest);
    for(int i=0;i<n;i++)
        if(rooms[i].is_booked && lower_copy(rooms[i].guest_name)==t)
            return &rooms[i];
    return nullptr;
}

void update_nights(Room& r,int nights){
    if(nights<=0){ write_line("Nights must be >= 1."); return; }
    r.nights=nights;
    r.discount_applied=(r.nights>=DISCOUNT_NIGHTS);
    write_line("Nights updated to "+std::to_string(r.nights)+" for "+r.guest_name);
}

void show_stats(Room rooms[], int n){
    int booked=0; double revenue=0, s=0,d=0,u=0;
    for(int i=0;i<n;i++) if(rooms[i].is_booked){
        booked++; double t=calc_total(rooms[i]); revenue+=t;
        if(rooms[i].type=="Single") s+=t; else if(rooms[i].type=="Double") d+=t; else if(rooms[i].type=="Suite") u+=t;
    }
    double occ = n? (100.0*booked/n): 0.0;
    write_line("\nHotel Stats");
    write_line("Rooms booked: "+std::to_string(booked)+"/"+std::to_string(n));
    write_line("Occupancy: "+std::to_string((int)occ)+"%");
    write_line("Projected revenue: $"+std::to_string((int)revenue));
    write_line("Revenue by type -> Single: $"+std::to_string((int)s)+
               ", Double: $"+std::to_string((int)d)+
               ", Suite: $"+std::to_string((int)u));
}

void book_room(Room rooms[], int n){
    check_availability(rooms,n);
    int idx = get_int("Enter room number to book")-1;
    if(idx<0||idx>=n||rooms[idx].is_booked){
        write_line("Invalid choice or already booked.");
        return;
    }

    Room& r=rooms[idx];
    write("Guest name: "); r.guest_name=read_line();
    r.nights = get_int("Nights");
    r.extras.breakfast = get_yes_no("Add breakfast ($15)?");
    r.extras.parking   = get_yes_no("Add parking ($10)?");
    write("City for weather (e.g., Melbourne): "); r.city_for_weather = read_line();

    r.discount_applied = (r.nights>=DISCOUNT_NIGHTS);
    r.is_booked = true;

    double totalAUD = calc_total(r);
    write_line("Booking confirmed for "+r.guest_name);
    write_line("Room: "+r.type+" | Nights: "+std::to_string(r.nights));
    write_line("Total (AUD): $"+std::to_string((int)totalAUD));
    if(!r.city_for_weather.empty()) write_line(weather_summary(r.city_for_weather));

    write("Other currency (EUR/JPY etc.) or 'n': ");
    string code = read_line();
    if(lower_copy(code)!="n"){
        double rate = fx_rate_AUD_to(code);
        write_line("Total in "+code+": "+std::to_string((int)(totalAUD*rate)));
    }

    #ifdef USE_SQLITE
      if(g_db){
          int new_id = db_insert_booking(idx, r);
          if(new_id>0) r.id_in_db = new_id;
      }
    #endif
}

void cancel_booking(Room rooms[], int n){
    show_bookings(rooms,n);
    int idx = get_int("Enter booking number to cancel")-1;
    if(idx>=0&&idx<n&&rooms[idx].is_booked){
        #ifdef USE_SQLITE
          if(rooms[idx].id_in_db>0) db_delete_booking(rooms[idx].id_in_db);
        #endif
        write_line("Cancelled booking for "+rooms[idx].guest_name);
        rooms[idx].is_booked=false; rooms[idx].guest_name=""; rooms[idx].nights=0;
        rooms[idx].extras=Extras{}; rooms[idx].discount_applied=false; rooms[idx].city_for_weather.clear(); rooms[idx].id_in_db=-1;
    }else write_line("Invalid choice or no booking found.");
}

void search_and_update(Room rooms[], int n){
    write("Search guest name: "); string name=read_line();
    Room* r = find_booking_by_guest(rooms,n,name);
    if(!r){ write_line("No booking found."); return; }
    int newN = get_int("New number of nights"); update_nights(*r,newN);

    #ifdef USE_SQLITE
      // replace row by simple delete/insert
      if(r->id_in_db>0) db_delete_booking(r->id_in_db);
      int idx=-1; for(int i=0;i<n;i++) if(&rooms[i]==r){ idx=i; break; }
      if(idx>=0) r->id_in_db = db_insert_booking(idx, *r);
    #endif
}

// ---------------- Main ----------------
int main(){
    const int ROOM_COUNT=5;
    Room rooms[ROOM_COUNT]={
        {"Single",80.0}, {"Single",80.0}, {"Double",120.0}, {"Double",120.0}, {"Suite",250.0}
    };

    write_line("Welcome to the Hotel Booking System!");

    #ifdef USE_SQLITE
      if(db_open()){ write_line("Database ready."); db_load_into_rooms(rooms,ROOM_COUNT); }
      else write_line("Database unavailable; running without persistence.");
    #endif

    bool running=true;
    while(running){
        show_menu(); write("Enter your choice: "); string c=read_line();
        if(c=="1")      book_room(rooms,ROOM_COUNT);
        else if(c=="2") check_availability(rooms,ROOM_COUNT);
        else if(c=="3") show_bookings(rooms,ROOM_COUNT);
        else if(c=="4") search_and_update(rooms,ROOM_COUNT);
        else if(c=="5") cancel_booking(rooms,ROOM_COUNT);
        else if(c=="6") show_stats(rooms,ROOM_COUNT);
        else if(c=="7"){
            #ifdef USE_SQLITE
              db_load_into_rooms(rooms,ROOM_COUNT); write_line("Reloaded from DB.");
            #else
              write_line("Persistence disabled in this build.");
            #endif
        }
        else if(c=="8"){ write_line("Goodbye!"); running=false; }
        else write_line("Invalid choice, try again.");
    }

    #ifdef USE_SQLITE
      if(g_db) sqlite3_close(g_db);
    #endif
  return 0;
}