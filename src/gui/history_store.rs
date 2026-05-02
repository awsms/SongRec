use crate::utils::csv_song_history::{HasSong, Song, SongHistoryRecord};
use gettextrs::gettext;
use log::error;
use std::collections::HashSet;
use std::error::Error;
use std::path::PathBuf;

#[derive(Debug, Clone)]
pub struct RecognitionHistoryStore {
    csv_path: PathBuf,
    records: Vec<SongHistoryRecord>,
}

#[derive(Debug, Clone)]
pub struct FavoritesStore {
    csv_path: PathBuf,
    records: Vec<SongHistoryRecord>,
    is_favorite: HashSet<Song>,
}

impl RecognitionHistoryStore {
    pub fn new(
        get_csv_path: fn() -> Result<PathBuf, Box<dyn Error>>,
    ) -> Result<Self, Box<dyn Error>> {
        let mut store = RecognitionHistoryStore {
            csv_path: get_csv_path()?,
            records: Vec::new(),
        };

        if let Err(error_info) = store.load() {
            error!(
                "{} {}",
                gettext("Error when reading the song history on the disk:"),
                error_info
            );
        }

        Ok(store)
    }

    pub fn records(&self) -> &[SongHistoryRecord] {
        &self.records
    }

    pub fn wipe_and_save(&mut self) {
        self.records.clear();
        self.save();
    }

    pub fn add_row_and_save(&mut self, record: SongHistoryRecord) {
        self.records.insert(0, record);
        self.save();
    }

    pub fn remove(&mut self, song_record: SongHistoryRecord) {
        let song = song_record.get_song();
        self.records
            .retain(|record| record.clone().get_song() != song);
        self.save();
    }

    pub fn remove_at(&mut self, index: usize) -> Option<SongHistoryRecord> {
        if index < self.records.len() {
            let removed = self.records.remove(index);
            self.save();
            Some(removed)
        } else {
            None
        }
    }

    fn load(&mut self) -> Result<(), Box<dyn Error>> {
        if let Ok(mut reader) = csv::ReaderBuilder::new()
            .flexible(true)
            .from_path(&self.csv_path)
        {
            let mut read = reader.deserialize().collect::<Vec<_>>();
            fn item_date(item: &csv::Result<SongHistoryRecord>) -> Option<chrono::NaiveDateTime> {
                let s = &item.as_ref().ok()?.recognition_date;
                chrono::NaiveDateTime::parse_from_str(s, "%c").ok()
            }
            read.sort_by_cached_key(item_date);
            self.records.clear();
            for result in read.into_iter().rev() {
                self.records.push(result?);
            }
        }
        Ok(())
    }

    fn save(&self) {
        let mut writer = csv::Writer::from_path(&self.csv_path).unwrap();

        for item in self.records.iter().rev() {
            writer.serialize(item).unwrap();
        }
        writer.flush().unwrap();
    }
}

impl FavoritesStore {
    pub fn new(
        get_csv_path: fn() -> Result<PathBuf, Box<dyn Error>>,
    ) -> Result<Self, Box<dyn Error>> {
        let mut store = FavoritesStore {
            csv_path: get_csv_path()?,
            records: Vec::new(),
            is_favorite: HashSet::<Song>::new(),
        };

        if let Err(error_info) = store.load() {
            error!(
                "{} {}",
                gettext("Error when reading the favorites on the disk:"),
                error_info
            );
        }

        Ok(store)
    }

    pub fn records(&self) -> &[SongHistoryRecord] {
        &self.records
    }

    pub fn add_row_and_save(&mut self, record: SongHistoryRecord) {
        let song = record.clone().get_song();
        if self.is_favorite.insert(song) {
            self.records.insert(0, record);
            self.save();
        }
    }

    pub fn remove_at(&mut self, index: usize) -> Option<SongHistoryRecord> {
        if index < self.records.len() {
            let removed = self.records.remove(index);
            self.is_favorite.remove(&removed.clone().get_song());
            self.save();
            Some(removed)
        } else {
            None
        }
    }

    fn load(&mut self) -> Result<(), Box<dyn Error>> {
        if let Ok(mut reader) = csv::ReaderBuilder::new()
            .flexible(true)
            .from_path(&self.csv_path)
        {
            self.records.clear();
            self.is_favorite.clear();
            for result in reader.deserialize() {
                let record: SongHistoryRecord = result?;
                self.is_favorite.insert(record.clone().get_song());
                self.records.insert(0, record);
            }
        }
        Ok(())
    }

    fn save(&self) {
        let mut writer = csv::Writer::from_path(&self.csv_path).unwrap();

        for item in self.records.iter().rev() {
            writer.serialize(item).unwrap();
        }
        writer.flush().unwrap();
    }
}
