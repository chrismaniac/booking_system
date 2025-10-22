#include "splashkit.h"
#include <algorithm>
#include <cctype>
#include <vector>
#include <cstdlib>

// Uncomment to disable database persistence
#define USE_SQLITE  

#ifdef USE_SQLITE
  #include <sqlite3.h>
#endif

// ---------------- Data model ----------------
// Struct for optional extras like breakfast and parking
struct Extras { bool breakfast=false; bool parking=false; };

// Struct representing a hotel room
struct Room {
    string type;              // Type of room: Single, Double, Suite
    double price_per_night;   // Price per night
    bool   is_booked=false;   // Whether the room is currently booked
    string guest_name;        // Guest who booked the room
    int    nights=0;          // Number of nights booked
    Extras extras{};          // Optional extras (breakfast/parking)
    bool   discount_applied=false; // True if >=5 nights → discount applied
    int    id_in_db=-1;       // Row ID in SQLite DB (-1 if not saved)
};

// Constants for pricing and discount logic
const double BREAKFAST_FEE = 15.0;
const double PARKING_FEE   = 10.0;
const int    DISCOUNT_NIGHTS = 5;    // Minimum nights for discount
const double DISCOUNT_RATE   = 0.10; // 10% discount

// ---------------- Small utils ----------------
// Convert a string to lowercase (used for case-insensitive comparisons)
string lower_copy(string s){
    transform(s.begin(), s.end(), s.begin(),
              [](unsigned char c){ return (char)tolower(c); });
    return s;
}

// Prompt user for an integer, keep retrying until valid
int get_int(const string &prompt){
    while(true){
        write(prompt + ": ");
        string s = read_line();
        if(is_integer(s)) return convert_to_integer(s);
        write_line("Please enter a whole number.");
    }
}

// Prompt user for a yes/no input, return true/false
bool get_yes_no(const string &prompt){
    while(true){
        write(prompt + " (y/n): ");
        string s = lower_copy(read_line());
        if(s=="y"||s=="yes") return true;
        if(s=="n"||s=="no")  return false;
        write_line("Please answer y or n.");
    }
}

// Calculate total cost of booking (including extras and discount)
double calc_total(const Room& r){
    double base = r.nights * r.price_per_night;
    if(r.discount_applied) base *= (1.0 - DISCOUNT_RATE);
    double add = (r.extras.breakfast ? BREAKFAST_FEE : 0.0)
               + (r.extras.parking   ? PARKING_FEE   : 0.0);
    return base + add;
}

// ---------------- SQLite (persistence) ----------------
#ifdef USE_SQLITE
sqlite3* g_db = nullptr; // Global database connection

// Run an SQL command and handle errors
bool db_exec(const string& sql){
    char* err=nullptr;
    int rc = sqlite3_exec(g_db, sql.c_str(), nullptr, nullptr, &err);
    if(rc!=SQLITE_OK){
        if(err){ write_line(string("SQL error: ")+err); sqlite3_free(err); }
        return false;
    }
    return true;
}

// Open the database and create the bookings table if missing
bool db_open(){
    if(sqlite3_open("hotel.db",&g_db)){
        write_line(string("DB open failed: ")+sqlite3_errmsg(g_db));
        return false;
    }
    db_exec("PRAGMA journal_mode=WAL;"); // Better concurrency
    return db_exec(
        "CREATE TABLE IF NOT EXISTS bookings ("
        "id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "room_index INT, room_type TEXT, price REAL,"
        "guest TEXT, nights INT, breakfast INT, parking INT, discount INT,"
        "total REAL, created_at TEXT DEFAULT CURRENT_TIMESTAMP);");
}

// Insert a booking into the database
int db_insert_booking(int room_index, const Room& r){
    sqlite3_stmt* st=nullptr;
    const char* INS =
      "INSERT INTO bookings (room_index,room_type,price,guest,nights,"
      "breakfast,parking,discount,total) VALUES (?,?,?,?,?,?,?,?,?);";
    if(sqlite3_prepare_v2(g_db,INS,-1,&st,nullptr)!=SQLITE_OK) return -1;

    // Bind booking data to SQL parameters
    sqlite3_bind_int   (st,1,room_index);
    sqlite3_bind_text  (st,2,r.type.c_str(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_double(st,3,r.price_per_night);
    sqlite3_bind_text  (st,4,r.guest_name.c_str(),-1,SQLITE_TRANSIENT);
    sqlite3_bind_int   (st,5,r.nights);
    sqlite3_bind_int   (st,6,r.extras.breakfast?1:0);
    sqlite3_bind_int   (st,7,r.extras.parking?1:0);
    sqlite3_bind_int   (st,8,r.discount_applied?1:0);
    sqlite3_bind_double(st,9,calc_total(r));

    // Execute and finalize
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    return rc==SQLITE_DONE ? (int)sqlite3_last_insert_rowid(g_db) : -1;
}

// Delete booking from database
bool db_delete_booking(int id){
    sqlite3_stmt* st=nullptr; const char* DEL="DELETE FROM bookings WHERE id=?;";
    if(sqlite3_prepare_v2(g_db,DEL,-1,&st,nullptr)!=SQLITE_OK) return false;
    sqlite3_bind_int(st,1,id);
    int rc = sqlite3_step(st); sqlite3_finalize(st);
    return rc==SQLITE_DONE;
}

// Load all bookings from DB into the in-memory rooms array
void db_load_into_rooms(Room rooms[], int n){
    // Reset all rooms
    for(int i=0;i<n;++i){
        rooms[i].is_booked=false; rooms[i].guest_name=""; rooms[i].nights=0;
        rooms[i].extras=Extras{}; rooms[i].discount_applied=false; rooms[i].id_in_db=-1;
    }

    const char* SEL="SELECT id,room_index,guest,nights,breakfast,parking,discount FROM bookings;";
    sqlite3_stmt* st=nullptr; if(sqlite3_prepare_v2(g_db,SEL,-1,&st,nullptr)!=SQLITE_OK) return;

    // Populate from rows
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
        r.id_in_db=id;
    }
    sqlite3_finalize(st);
}
#endif

// ---------------- Core features ----------------
// Show main menu options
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

// List available rooms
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

// Show all current bookings
void show_bookings(Room rooms[], int n){
    write_line("\nCurrent bookings:");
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

// Find a booking by guest name (returns pointer to Room)
Room* find_booking_by_guest(Room rooms[], int n, const string& guest){
    string t=lower_copy(guest);
    for(int i=0;i<n;i++)
        if(rooms[i].is_booked && lower_copy(rooms[i].guest_name)==t)
            return &rooms[i];
    return nullptr;
}

// Update number of nights (using reference)
void update_nights(Room& r,int nights){
    if(nights<=0){ write_line("Nights must be >= 1."); return; }
    r.nights=nights;
    r.discount_applied=(r.nights>=DISCOUNT_NIGHTS);
    write_line("Nights updated to "+std::to_string(r.nights)+" for "+r.guest_name);
}

// Display hotel statistics (occupancy, revenue, etc.)
void show_stats(Room rooms[], int n){
    int booked=0; double revenue=0, s=0,d=0,u=0;
    for(int i=0;i<n;i++) if(rooms[i].is_booked){
        booked++; double t=calc_total(rooms[i]); revenue+=t;
        if(rooms[i].type=="Single") s+=t; else if(rooms[i].type=="Double") d+=t; else if(rooms[i].type=="Suite") u+=t;
    }
    double occ = n? (100.0*booked/n): 0.0;
    write_line("\nHotel stats");
    write_line("Rooms booked: "+std::to_string(booked)+"/"+std::to_string(n));
    write_line("Occupancy: "+std::to_string((int)occ)+"%");
    write_line("Projected revenue: $"+std::to_string((int)revenue));
    write_line("Revenue by type -> Single: $"+std::to_string((int)s)+
               ", Double: $"+std::to_string((int)d)+
               ", Suite: $"+std::to_string((int)u));
}

// Book a room
void book_room(Room rooms[], int n){
    check_availability(rooms,n);
    int idx = get_int("Enter room number to book")-1;
    if(idx<0||idx>=n||rooms[idx].is_booked){
        write_line("Invalid choice or already booked.");
        return;
    }

    // Collect booking details
    Room& r=rooms[idx];
    write("Guest name: "); r.guest_name=read_line();
    r.nights = get_int("Nights");
    r.extras.breakfast = get_yes_no("Add breakfast ($15)?");
    r.extras.parking   = get_yes_no("Add parking ($10)?");

    r.discount_applied = (r.nights>=DISCOUNT_NIGHTS);
    r.is_booked = true;

    // Show confirmation
    double totalAUD = calc_total(r);
    write_line("Booking confirmed for "+r.guest_name);
    write_line("Room: "+r.type+" | Nights: "+std::to_string(r.nights));
    write_line("Total: $"+std::to_string((int)totalAUD));

    #ifdef USE_SQLITE
      if(g_db){
          int new_id = db_insert_booking(idx, r);
          if(new_id>0) r.id_in_db = new_id;
      }
    #endif
}

// Cancel a booking
void cancel_booking(Room rooms[], int n){
    show_bookings(rooms,n);
    int idx = get_int("Enter booking number to cancel")-1;
    if(idx>=0&&idx<n&&rooms[idx].is_booked){
        #ifdef USE_SQLITE
          if(rooms[idx].id_in_db>0) db_delete_booking(rooms[idx].id_in_db);
        #endif
        write_line("Cancelled booking for "+rooms[idx].guest_name);
        rooms[idx].is_booked=false; rooms[idx].guest_name=""; rooms[idx].nights=0;
        rooms[idx].extras=Extras{}; rooms[idx].discount_applied=false; rooms[idx].id_in_db=-1;
    }else write_line("Invalid choice or no booking found.");
}

// Search booking by guest and update nights
void search_and_update(Room rooms[], int n){
    write("Search guest name: "); string name=read_line();
    Room* r = find_booking_by_guest(rooms,n,name);
    if(!r){ write_line("No booking found."); return; }
    int newN = get_int("New number of nights");
    update_nights(*r,newN);

    // Update database
    #ifdef USE_SQLITE
      if(r->id_in_db>0) db_delete_booking(r->id_in_db);
      int idx=-1; for(int i=0;i<n;i++) if(&rooms[i]==r){ idx=i; break; }
      if(idx>=0) r->id_in_db = db_insert_booking(idx, *r);
    #endif
}

// ---------------- Main ----------------
int main(){
    // Define hotel rooms (2 singles, 2 doubles, 1 suite)
    const int ROOM_COUNT=5;
    Room rooms[ROOM_COUNT]={
        {"Single",80.0}, {"Single",80.0},
        {"Double",120.0},{"Double",120.0},
        {"Suite",250.0}
    };

    write_line("Welcome to the Hotel Booking System!");

    #ifdef USE_SQLITE
      if(db_open()){ write_line("Database ready."); db_load_into_rooms(rooms,ROOM_COUNT); }
      else write_line("Database unavailable; running without persistence.");
    #endif

    // Main menu loop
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

    // Close DB connection if used
    #ifdef USE_SQLITE
      if(g_db) sqlite3_close(g_db);
    #endif
    return 0;
}
